use super::{SLOTS, SlotKey, USERS, input};
use relift_orbis_stage::fast_aot::geometry::unit::unit_many::{
    LinkRecord, ManyPin, ManyRecord, PlainPin,
};

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn source(count: usize, clip: u32) -> (Vec<u8>, Vec<u8>) {
    let (mut h, mut code) = input();
    let mut tail = Vec::new();
    if clip != 0 {
        h[108..112].copy_from_slice(&0x44u32.to_le_bytes());
        h[116..120].copy_from_slice(&(0x400000 | clip).to_le_bytes());
        if clip == 3 {
            code.splice(32..32, bytes(&[0xf80000d3, 0x03030303]));
        } else {
            code[32..36].copy_from_slice(&0xf80000cfu32.to_le_bytes());
            tail.extend([0xf80008d0 | clip, 0x03030303]);
        }
    }
    h[100..104].copy_from_slice(&(2 * (count as u32 - 1)).to_le_bytes());
    for n in 0..count {
        let (mask, regs) = if n == 0 || n + 1 == count {
            (15, 0x08060504)
        } else {
            (1, 3)
        };
        tail.extend([0xf8000200 | (n as u32) << 4 | mask, regs]);
    }
    let end = code.len() - 8;
    code.splice(end..end, bytes(&tail));
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    (h, code)
}

fn layout(count: usize, flat: u32) -> LinkRecord {
    let mut channels = [0; 4];
    for n in 0..count {
        let mask = if n == 0 {
            3
        } else if n + 1 == count {
            12
        } else {
            1
        };
        channels[n / 8] |= mask << (4 * (n % 8));
    }
    let controls = (0..count as u32)
        .map(|n| n | ((flat >> n & 1) << 10))
        .collect();
    LinkRecord {
        channels,
        flat,
        controls,
        provoking_last: false,
        packed: false,
    }
}

fn pin(count: usize, clip: u32, link: &LinkRecord) -> Result<ManyPin, String> {
    let (h, code) = source(count, clip);
    ManyPin::compile(&h, &code, &USERS, SLOTS, false, link.pixel(), link.packed)
}

#[test]
fn exact_links() {
    for (name, count, clip, flat) in [
        ("flat", 2, 0, 3),
        ("smooth", 2, 0, 0),
        ("mixed", 2, 0, 1),
        ("clip", 5, 1, 1),
        ("xy", 4, 3, 1),
        ("wide", 12, 15, 1),
    ] {
        let link = layout(count, flat);
        let p = pin(count, clip, &link).unwrap();
        let fresh = pin(count, clip, &link).unwrap();
        let row = fresh.record();
        assert_eq!(
            p.verify(std::slice::from_ref(row), link.pixel(), false),
            Ok(())
        );
        assert!(row.link == link);
        assert_eq!(row.slots, SLOTS);
        assert_eq!(row.clip_mask, clip);
        let g = &row.geometry;
        assert_eq!(g.publication_abi, if count > 9 { 3 } else { 2 });
        assert_eq!(g.variants.each_ref().map(|m| m.waves), [1, 2]);
        assert_ne!(g.variants[0].compute, g.variants[1].compute);
        assert_eq!(&*g.entry_users, &USERS);
        fixture(name, row, count, clip);
    }
}

#[test]
fn link_misses() {
    let link = layout(17, 1);
    let p = pin(17, 0, &link).unwrap();
    let row = p.record();
    assert_eq!(row.geometry.link_extension, Some([15, 0, 12, 0]));
    let rows = std::slice::from_ref(row);
    assert_eq!(
        p.verify(&[], link.pixel(), false),
        Err("FAST missing many record")
    );
    assert_eq!(
        p.verify(&[row.clone(), row.clone()], link.pixel(), false),
        Err("FAST ambiguous many records")
    );
    for (field, why) in [
        "FAST many channels",
        "FAST many flat",
        "FAST many controls",
        "FAST many provoking vertex",
        "FAST many packing",
    ]
    .into_iter()
    .enumerate()
    {
        let mut other = row.clone();
        match field {
            0 => other.link.channels[2] ^= 4,
            1 => other.link.flat ^= 2,
            2 => other.link.controls[16] ^= 1,
            3 => other.link.provoking_last = true,
            _ => other.link.packed = true,
        }
        assert_eq!(
            p.verify(rows, other.link.pixel(), other.link.packed),
            Err(why),
            "independent layout: {why}"
        );
        assert_eq!(
            p.verify(&[other], link.pixel(), false),
            Err(why),
            "candidate: {why}"
        );
    }
    for i in 0..9 {
        let mut other = row.clone();
        other.geometry.link_key.as_mut().unwrap()[i] ^= 1;
        assert!(p.verify(&[other], link.pixel(), false).is_err());
    }
    for i in 0..4 {
        let mut other = row.clone();
        other.geometry.link_extension.as_mut().unwrap()[i] ^= 1;
        assert!(p.verify(&[other], link.pixel(), false).is_err());
    }
    for i in 0..11 {
        let mut other = row.clone();
        match i {
            0 => other.geometry.variants[0].compute[0] ^= 1,
            1 => other.geometry.variants[1].compute[0] ^= 1,
            2 => other.geometry.reader[0] ^= 1,
            3 => other.geometry.link_extension = None,
            4 => other.geometry.publication_abi ^= 1,
            5 => other.geometry.scratch_words ^= 1,
            6 => other.geometry.publication_words ^= 1,
            7 => other.slots.declared[0] ^= 1,
            8 => other.slots.reserved[1] ^= 1,
            9 => other.clip_mask ^= 1,
            _ => *other.geometry.payload.last_mut().unwrap() ^= 1,
        }
        assert!(p.verify(&[other], link.pixel(), false).is_err());
    }
}

#[test]
fn invalid_layouts() {
    let link = layout(3, 1);
    for (i, why) in [
        "missing PARAM link",
        "DEFAULT_VAL",
        "OFFSET",
        "FLAT_SHADE",
        "input mode",
        "channel proof",
        "last provoking vertex",
        "packing",
        "undeclared input",
    ]
    .into_iter()
    .enumerate()
    {
        let mut bad = link.clone();
        match i {
            0 => bad.controls = Box::default(),
            1 => bad.controls[1] |= 0x20,
            2 => bad.controls.swap(1, 2),
            3 => bad.flat ^= 1,
            4 => bad.controls[1] |= 0x80,
            5 => bad.channels[0] |= 0x20,
            6 => bad.provoking_last = true,
            7 => bad.packed = true,
            _ => bad.channels[3] = 1,
        }
        let err = pin(3, 0, &bad).err().unwrap();
        assert!(err.contains(why), "expected {why}, got {err}");
    }
}

#[test]
fn resource_identity() {
    let link = layout(1, 0);
    let (mut h, mut code) = source(1, 0);
    let loads = [
        0xf40c0400,
        0xfa000000,
        0xf4080600,
        0xfa000020,
        0xbf8cc07f,
        0xf09c0708,
        (6 << 21) | (4 << 16),
        0xbf8c3f70,
        0x7e000106 | (46 << 9),
    ];
    let (mut plain, mut body) = input();
    body.splice(32..32, bytes(&loads));
    plain[68..72].copy_from_slice(&(body.len() as u32).to_le_bytes());
    plain[240] = 15;
    let plain = extended(plain);
    let pin = |bank| PlainPin::compile(&plain, &body, &USERS, SlotKey::default(), bank);
    assert!(
        pin(false)
            .err()
            .unwrap()
            .contains("FAST math table required")
    );
    let candidate = pin(true).unwrap();
    let geometry = &candidate.record().geometry;
    assert_eq!((geometry.images, geometry.image_capacity), (4, 4));
    assert!(geometry.math_required);
    assert_eq!(geometry.math, Some([3, 1, 2]));
    assert_eq!(geometry.sh[&0x8a], 0x002c000f);
    assert_eq!(geometry.publication_abi, 1);
    code.splice(32..32, bytes(&loads));
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    let compile = |bank| ManyPin::compile(&h, &code, &USERS, SLOTS, bank, link.pixel(), false);
    let err = compile(false).err().unwrap();
    assert!(err.contains("FAST math table required"), "{err}");
    let p = compile(true).unwrap();
    let g = &p.record().geometry;
    assert_eq!((g.images, g.image_capacity), (4, 4));
    assert!(g.math_required);
    assert_eq!(g.math, Some([3, 1, 2]));
    for i in 0..4 {
        let mut row = p.record().clone();
        match i {
            0 => row.geometry.math = None,
            1 => row.geometry.math_required = false,
            2 => row.geometry.images = 0,
            _ => row.geometry.image_capacity = 0,
        }
        assert_eq!(
            p.verify(&[row], link.pixel(), false),
            Err("FAST many identity")
        );
    }
}

pub(super) fn extended(mut h: Vec<u8>) -> Vec<u8> {
    let cx = h[96..144].to_vec();
    h[96..144].fill(0);
    h.splice(236..236, bytes(&[0x80, 17, 0x80, 23]));
    let delta = (h.len() - 24) as u64;
    h[24..32].copy_from_slice(&delta.to_le_bytes());
    h.extend(cx);
    h.extend(bytes(&[
        0x291,
        64 | (64 << 11) | (64 << 22),
        0x1ff,
        64,
        0x2ab,
        17,
        0x2ce,
        0,
    ]));
    let len = h.len() as u32;
    h[64..68].copy_from_slice(&len.to_le_bytes());
    h[91..93].copy_from_slice(&[10, 6]);
    h
}

#[test]
fn extended_unit_identity() {
    use relift_gpu_amdgpu::lower::fast_aot::Obligation;
    use relift_orbis_stage::fast_aot::geometry::GeometryPin;
    let (h, code) = input();
    let h = extended(h);
    let plain =
        PlainPin::compile(&h, &code, &USERS, SLOTS, false).expect("extended unit projection");
    let g = &plain.record().geometry;
    assert_eq!(g.required.last(), Some(&Obligation::UnknownContextEffect));
    assert_eq!(g.required[0], Obligation::UnitGroupDraw);
    assert_eq!(g.context[&0x2ab], 17);
    assert_eq!(bytes(&g.header), h);
    assert_eq!(g.publication_abi, 1);
    assert_eq!(g.variants.each_ref().map(|m| m.waves), [1, 2]);
    assert_eq!(
        super::UnitPin::compile(&h, &code, &USERS, SLOTS)
            .err()
            .as_deref(),
        Some("context_launch")
    );
    assert_eq!(
        GeometryPin::compile(&h, &code, &USERS, false, None, None)
            .err()
            .as_deref(),
        Some("context_launch")
    );
    for at in [240, 248, h.len() - 12] {
        let mut changed = h.clone();
        changed[at] ^= 1;
        let other = PlainPin::compile(&changed, &code, &USERS, SLOTS, false).unwrap();
        assert_eq!(
            plain.verify(std::slice::from_ref(other.record())),
            Err("FAST plain identity")
        );
    }
    let (h, code) = source(2, 0);
    let link = layout(2, 0);
    let p = ManyPin::compile(
        &extended(h),
        &code,
        &USERS,
        SLOTS,
        false,
        link.pixel(),
        false,
    )
    .unwrap();
    let r = p.record();
    assert_eq!(
        r.geometry.required.last(),
        Some(&Obligation::UnknownContextEffect)
    );
    assert_eq!(r.geometry.publication_abi, 2);
    assert_eq!(
        p.verify(std::slice::from_ref(r), link.pixel(), false),
        Ok(())
    );
}

#[test]
fn unit_header_misses() {
    let (h, code) = input();
    let h = extended(h);
    let n = h.len();
    let mut point = h.clone();
    point[n - 28..n - 24].copy_from_slice(&0x400801u32.to_le_bytes());
    point[n - 20..n - 16].copy_from_slice(&128u32.to_le_bytes());
    point[n - 4..].copy_from_slice(&128u32.to_le_bytes());
    assert_eq!(
        PlainPin::compile(&point, &code, &USERS, SLOTS, false)
            .err()
            .as_deref(),
        Some("unit_onchip")
    );
    for (at, mask, reason) in [
        (n - 28, 1u32, "unit_onchip"),
        (n - 28, 1 << 11, "unit_onchip"),
        (n - 28, 1 << 22, "unit_onchip"),
        (n - 20, 1, "unit_max_output"),
        (n - 20, 1 << 31, "unit_max_output"),
        (n - 4, 1, "unit_max_vertices"),
        (n - 4, 1 << 31, "unit_max_vertices"),
        (n - 44, 129, "unit_subgroup"),
        (n - 44, 1 << 9, "unit_subgroup"),
        (n - 16, 1, "context_unknown"),
        (244, 1, "sh_unknown"),
        (90, 1, "header"),
    ] {
        let mut bad = h.clone();
        for (byte, part) in bad[at..].iter_mut().zip(mask.to_le_bytes()) {
            *byte ^= part;
        }
        assert_eq!(
            PlainPin::compile(&bad, &code, &USERS, SLOTS, false)
                .err()
                .as_deref(),
            Some(reason),
            "at {at}"
        );
    }
}

#[test]
fn plain_identity() {
    let (h, code) = input();
    let p = PlainPin::compile(&h, &code, &USERS, SLOTS, false).unwrap();
    let fixed = super::UnitPin::compile(&h, &code, &USERS, SLOTS).unwrap();
    let row = p.record();
    assert!(!row.geometry.context.contains_key(&0x291));
    assert!(row.geometry == fixed.record().geometry);
    let mut short = h.clone();
    let delta = (short.len() - 24) as u64;
    short[24..32].copy_from_slice(&delta.to_le_bytes());
    short[91] = 7;
    short.extend_from_slice(&h[96..144]);
    short[96..144].fill(0);
    short.extend(bytes(&[0x1ff, 64]));
    let len = short.len();
    short[64..68].copy_from_slice(&(len as u32).to_le_bytes());
    let partial = PlainPin::compile(&short, &code, &USERS, SLOTS, false).unwrap();
    assert_eq!(partial.record().geometry.context[&0x1ff], 64);
    assert!(!partial.record().geometry.context.contains_key(&0x291));
    short[len - 4] ^= 1;
    assert_eq!(
        PlainPin::compile(&short, &code, &USERS, SLOTS, false)
            .err()
            .as_deref(),
        Some("unit_max_output")
    );
    assert_eq!(row.slots, SLOTS);
    assert_eq!(p.verify(std::slice::from_ref(row)), Ok(()));
    assert_eq!(p.verify(&[]), Err("FAST missing plain record"));
    assert_eq!(
        p.verify(&[row.clone(), row.clone()]),
        Err("FAST ambiguous plain records")
    );
    for i in 0..10 {
        let mut stale = row.clone();
        let g = &mut stale.geometry;
        match i {
            0 => g.variants[0].compute[0] ^= 1,
            1 => g.variants[1].compute[0] ^= 1,
            2 => g.reader[0] ^= 1,
            3 => g.publication_abi ^= 1,
            4 => g.link_key = Some([0; 9]),
            5 => g.math = Some([3, 1, 2]),
            6 => g.images ^= 1,
            7 => stale.slots.reserved[1] ^= 1,
            8 => g.required.clear(),
            _ => *g.payload.last_mut().unwrap() ^= 1,
        }
        assert_eq!(p.verify(&[stale]), Err("FAST plain identity"));
    }
    let (h, code) = source(1, 0);
    assert_eq!(
        PlainPin::compile(&h, &code, &USERS, SLOTS, false)
            .err()
            .as_deref(),
        Some("FAST plain exports")
    );
    let (mut h, mut code) = input();
    h[108..112].copy_from_slice(&0x44u32.to_le_bytes());
    h[116..120].copy_from_slice(&0x400003u32.to_le_bytes());
    code.splice(32..32, bytes(&[0xf80000d3, 0x03030303]));
    h[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    assert_eq!(
        PlainPin::compile(&h, &code, &USERS, SLOTS, false)
            .err()
            .as_deref(),
        Some("FAST plain exports")
    );
}

const CANARY: u32 = 0xdec0_adde;
const INDEX: u32 = 1 << 10 | 2 << 20;
const POS: [[f32; 4]; 3] = [
    [-1., -1., 0.25, 1.],
    [3., -1., 0.25, 1.],
    [-1., 3., 0.25, 1.],
];
const COLOR: [[f32; 4]; 3] = [[0., 1., 0., 1.], [1., 0., 0., 1.], [0., 1., 1., 0.]];

fn entry(row: &ManyRecord, waves: u32) -> Vec<u32> {
    let rows = &row.geometry.rows;
    let stride = 32 + 66 * rows.len();
    let words = 48 + stride * waves as usize;
    let mut abi = vec![0; words];
    abi[34..38].copy_from_slice(&[0x1000, 0, 4, 7]);
    abi[42..48].copy_from_slice(&[1, words as u32, waves, 9, 0xc0, rows.len() as u32]);
    for (worker, wave) in abi[48..].chunks_mut(stride).enumerate() {
        let w = worker as u32;
        wave[..10].copy_from_slice(&[127, w, w << 24, 0, 0, w, 0, 0, 511, 511]);
        wave[10..19].copy_from_slice(&USERS.map(u32::from));
        wave[21..30].copy_from_slice(&[
            if w == 0 { 7 } else { 0 },
            0,
            3,
            0,
            0,
            0,
            0,
            1 << 12,
            1 - w,
        ]);
        for (&(reg, lanes), v) in rows.iter().zip(wave[32..].as_chunks_mut::<66>().0) {
            v[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
            v[2..].fill(CANARY);
            for i in 0..3 {
                v[i + 2] = match reg {
                    0..=3 => POS[i][reg as usize].to_bits(),
                    4..=6 => COLOR[i][reg as usize - 4].to_bits(),
                    7 => INDEX,
                    8 => COLOR[i][3].to_bits(),
                    _ => panic!("unexpected row"),
                };
            }
        }
    }
    abi
}

/// Independent slot, key and publication expectations. The second worker
/// bypasses allocation and reaches the exports with both masks empty.
fn fixture(name: &str, row: &ManyRecord, count: usize, clip: u32) {
    let g = &row.geometry;
    let base = if count > 9 { 914 } else { 910 };
    let mut output = vec![CANARY; base + 512 * (count + usize::from(clip != 0))];
    let mut scratch = vec![0; 16 + 640 * (3 + count.max(9))];
    assert_eq!(g.scratch_words as usize, scratch.len());
    assert_eq!(g.publication_words as usize, output.len());
    scratch[2..12].copy_from_slice(&[1, 0, 1, 0, 3, 0, 1, 0, 0, 1]);
    scratch[16..18].copy_from_slice(&[1, INDEX]);
    output[512..515].copy_from_slice(&[0, 1, 2]);
    output[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
    let mut writes = [0; 4];
    for i in 0..3 {
        let pos = POS[i].map(f32::to_bits);
        let at = 656 + 5 * i;
        scratch[at] = 15;
        scratch[at + 1..at + 5].copy_from_slice(&pos);
        output[4 * i..4 * i + 4].copy_from_slice(&pos);
        let mut plane = base + 4 * i;
        let mut emit = |id: usize, mask: u32, values: [f32; 4]| {
            let at = 16 + 640 * id + 5 * i;
            scratch[at] = mask;
            for (c, value) in values.into_iter().enumerate() {
                if mask & (1 << c) != 0 {
                    scratch[at + 1 + c] = value.to_bits();
                    output[plane + c] = value.to_bits();
                }
            }
            plane += 512;
        };
        if clip != 0 {
            emit(2, clip, [1.; 4]);
        }
        for n in 0..count {
            let (mask, values) = if n == 0 || n + 1 == count {
                (15, COLOR[i])
            } else {
                (1, [1.; 4])
            };
            writes[n / 8] |= mask << (4 * (n % 8));
            emit(3 + n, mask, values);
        }
    }
    let link = &row.link;
    let key = [
        if count > 9 { 3 } else { 2 },
        clip,
        count as u32,
        writes[0],
        writes[1],
        count as u32,
        link.flat,
        link.channels[0],
        link.channels[1],
    ];
    assert_eq!(g.link_key, Some(key));
    output[901..910].copy_from_slice(&key);
    if count > 9 {
        output[910..914].copy_from_slice(&[
            writes[2],
            writes[3],
            link.channels[2],
            link.channels[3],
        ]);
    }
    for variant in &g.variants {
        let waves = variant.waves;
        scratch[3] = waves - 1;
        let abi = entry(row, waves);
        if let Some(dir) = std::env::var_os("RELIFT_UNITMANY_FIXTURES") {
            let root = std::path::PathBuf::from(dir);
            for (ext, words) in [
                ("spv", variant.compute.as_ref()),
                ("reader", g.reader.as_ref()),
                ("abi", &abi),
                ("want", &scratch),
                ("pub", &output),
            ] {
                relift_cache::write_if_changed(
                    &root.join(format!("{name}{waves}.{ext}")),
                    &bytes(words),
                )
                .unwrap();
            }
        }
    }
}
