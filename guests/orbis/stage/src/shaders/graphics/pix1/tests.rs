use super::*;

fn fixture() -> ([u8; 176], Vec<u8>, Request) {
    let mut header = [0; 176];
    header[..8].copy_from_slice(b"1234\x18\0\0\0");
    header[24..32].copy_from_slice(&72i64.to_le_bytes());
    header[32..40].copy_from_slice(&112i64.to_le_bytes());
    header[90] = 1;
    header[92] = 4;
    for (bytes, value) in header[96..].as_chunks_mut::<4>().0.iter_mut().zip([
        0x1c4u32, 0, 0x1c5, 9, 0x1b3, 0x302, 0x1b4, 0x302, 0x1b6, 1, 0x1b8, 0, 8, 0, 9, 0, 10,
        0xc0000, 11, 4,
    ]) {
        *bytes = value.to_le_bytes();
    }
    let words = [
        0xbe86_0385u32,
        0xf400_0100,
        0xfa00_3ffc,
        0xbf8c_c07f,
        0x8086_8106,
        0xbf07_8206,
        0xbf85_fffa,
        0x7e08_0204,
        0xf800_180f,
        0x0404_0404,
        0xbf81_0000,
    ];
    let code: Vec<_> = words.into_iter().flat_map(u32::to_le_bytes).collect();
    header[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    let request = Request {
        layout_version: 1,
        limits: Limits {
            ranges: 1,
            slots: 0,
            fuel: 12,
        },
        link: vec![0],
        math_bank: false,
    };
    (header, code, request)
}

#[test]
fn stale_layout() {
    let (header, code, mut request) = fixture();
    request.layout_version = 0;
    assert_eq!(
        Catalog::default().record(&header, &code, request, &Authored),
        Err("PIX1 layout version".into())
    );
}

#[test]
fn source_refusals() {
    let (mut header, code, request) = fixture();
    let record = |header: &[u8], code: &[u8]| {
        Catalog::default().record(header, code, request.clone(), &Authored)
    };
    assert_eq!(record(&header, &code[4..]), Err("PIX1 code extent".into()));
    header[90] = 2;
    assert_eq!(record(&header, &code), Err("PIX1 pixel stage".into()));
    header[90] = 1;
    header[136..140].copy_from_slice(&0x1b9u32.to_le_bytes());
    assert_eq!(record(&header, &code), Err("PIX1 missing PS field".into()));
    header[136..140].copy_from_slice(&0x1b6u32.to_le_bytes());
    assert_eq!(record(&header, &code), Err("PIX1 context table".into()));
}

#[test]
fn checked_row_still_wins() {
    let (header, code, request) = fixture();
    let mut catalog = Catalog::default();
    let result = catalog.record(&header, &code, request, &Authored);
    if cfg!(feature = "checked-pixel-rows") {
        assert_eq!(result, Err("PIX1 ordinary row wins".into()));
        assert_eq!(catalog.totals().unwrap().conditionally_emitted, 0);
    } else {
        result.unwrap();
        assert_eq!(catalog.totals().unwrap().conditionally_emitted, 1);
    }
}

struct Authored;

impl Emitter for Authored {
    fn emit(&self, key: &Key, options: &Options) -> Result<Module, String> {
        assert!(options.wave64 && !options.ieee && options.dx10_clamp == Some(false));
        assert_eq!(key.user_mask, 3);
        Ok(Module {
            key: key.clone(),
            fragment: fragment(),
            requirements: Requirements {
                shader_mask: 15,
                channels: [1, 0, 0, 0],
                barycentric: true,
                sites: vec![Site {
                    id: 1,
                    kind: 1,
                    node: 1,
                    dwords: 1,
                }],
                uses: vec![],
                hints: vec![],
            },
        })
    }
}

/// Authored envelope for catalog checks only, not a translation of the guest fixture.
fn fragment() -> Vec<u32> {
    let mut words = vec![0x0723_0203, 0x0001_0500, 0, 22, 0];
    let mut op = |opcode: u32, args: &[u32]| {
        words.push(((args.len() as u32 + 1) << 16) | opcode);
        words.extend_from_slice(args);
    };
    for cap in [1, 11, 4466, 4467, 5284] {
        op(17, &[cap]);
    }
    let extension = b"SPV_KHR_fragment_shader_barycentric\0";
    let args: Vec<_> = extension
        .as_chunks::<4>()
        .0
        .iter()
        .copied()
        .map(u32::from_le_bytes)
        .collect();
    op(10, &args);
    op(14, &[0, 1]);
    op(15, &[4, 1, 0x6e69_616d, 0, 8, 9, 10, 14]);
    op(16, &[1, 7]);
    op(16, &[1, 4461, 32]);
    op(16, &[1, 4462, 32]);
    op(71, &[5, 6, 4]);
    op(71, &[6, 2]);
    op(72, &[6, 0, 35, 0]);
    for (id, binding) in [(8, 0), (9, 1), (10, 137)] {
        op(71, &[id, 34, 1]);
        op(71, &[id, 33, binding]);
    }
    op(71, &[14, 30, 0]);
    op(19, &[2]);
    op(33, &[3, 2]);
    op(21, &[4, 32, 0]);
    op(29, &[5, 4]);
    op(30, &[6, 5]);
    op(32, &[7, 12, 6]);
    for id in [8, 9, 10] {
        op(59, &[7, id, 12]);
    }
    op(22, &[11, 32]);
    op(23, &[12, 11, 4]);
    op(32, &[13, 3, 12]);
    op(59, &[13, 14, 3]);
    op(46, &[12, 15]);
    op(32, &[17, 12, 4]);
    op(43, &[4, 18, 0]);
    op(43, &[4, 19, 1]);
    op(54, &[2, 1, 0, 3]);
    op(248, &[16]);
    op(65, &[17, 20, 10, 18, 18]);
    op(241, &[4, 21, 20, 19, 18, 19]);
    op(62, &[14, 15]);
    op(253, &[]);
    op(56, &[]);
    words
}

fn candidate() -> Module {
    let (header, code, request) = fixture();
    let (key, options) = Key::parse(&header, &code, request).unwrap();
    Authored.emit(&key, &options).unwrap()
}

#[test]
fn reject_bad_envelopes() {
    let key = candidate().key;
    let check = |module| Catalog::default().insert(&key, module);
    let mut m = candidate();
    m.key.user_mask = 1;
    assert_eq!(check(m), Err("PIX1 emitted key".into()));
    let mut m = candidate();
    let start = m
        .fragment
        .iter()
        .position(|&word| word == (9 << 16 | 15))
        .unwrap();
    m.fragment[start + 1] = 5;
    assert_eq!(check(m), Err("PIX1 fragment entry".into()));
    let mut m = candidate();
    let entry = m.fragment[start..start + 9].to_vec();
    m.fragment.splice(start..start, entry);
    assert_eq!(check(m), Err("PIX1 duplicate entry".into()));
    let mut m = candidate();
    m.fragment.pop();
    assert_eq!(check(m), Err("PIX1 incomplete fragment".into()));
    let mut m = candidate();
    m.requirements.sites.push(m.requirements.sites[0]);
    assert_eq!(check(m), Err("PIX1 site order".into()));
}

#[test]
fn unique_programs_and_conflicts() {
    let key = candidate().key;
    let mut catalog = Catalog::default();
    catalog.insert(&key, candidate()).unwrap();
    assert_eq!(
        catalog.insert(&key, candidate()),
        Err("PIX1 duplicate row".into())
    );
    assert_eq!(catalog.totals().unwrap().entries, 1);
    let mut other = candidate();
    other.key.limits.fuel += 1;
    catalog.insert(&other.key.clone(), other).unwrap();
    let totals = catalog.totals().unwrap();
    assert_eq!((totals.entries, totals.conditionally_emitted), (2, 1));
    assert_eq!(totals.requirements["immutable ranges"], 2);
    let mut conflict = candidate();
    conflict.fragment[2] = 1;
    assert_eq!(
        catalog.insert(&key, conflict),
        Err("PIX1 conflicting payload".into())
    );
    assert!(matches!(catalog.totals(), Err("PIX1 conflicting payload")));
}
#[test]
fn metadata_conflict_is_fatal() {
    let mut catalog = Catalog::default();
    let key = candidate().key;
    catalog.insert(&key, candidate()).unwrap();
    let mut second = candidate();
    second.requirements.hints.push(Hint {
        site: 1,
        pair: 0,
        bytes: 4,
    });
    assert_eq!(
        catalog.insert(&key, second),
        Err("PIX1 conflicting payload".into())
    );
    assert!(matches!(catalog.totals(), Err("PIX1 conflicting payload")));
}

#[test]
fn complete_identity() {
    let (mut header, mut code, request) = fixture();
    let (key, _) = Key::parse(&header, &code, request.clone()).unwrap();
    let mut changed = request.clone();
    changed.link[0] = 1;
    assert!(key != Key::parse(&header, &code, changed).unwrap().0);
    let mut changed = request.clone();
    changed.math_bank = true;
    assert!(key != Key::parse(&header, &code, changed).unwrap().0);
    header[164..168].copy_from_slice(&0x2c0000u32.to_le_bytes());
    let (clamped, options) = Key::parse(&header, &code, request.clone()).unwrap();
    assert!(key != clamped && options.dx10_clamp == Some(true));
    code.extend_from_slice(&0xbf81_0000u32.to_le_bytes());
    header[68..72].copy_from_slice(&(code.len() as u32).to_le_bytes());
    let (suffix, _) = Key::parse(&header, &code, request).unwrap();
    assert!(suffix.original != clamped.original);
}
#[test]
fn resource_contract() {
    let mut m = candidate();
    m.key.limits.slots = 1;
    m.requirements.sites.push(Site {
        id: 2,
        kind: 4,
        node: 2,
        dwords: 2,
    });
    assert_eq!(
        m.requirements.validate(&m.key),
        Err("PIX1 missing image use")
    );
    m.requirements.uses.push(ImageUse {
        id: 1,
        site: 2,
        opcode: 36,
        dmask: 3,
        image_sgpr: 8,
        sampler_sgpr: Some(16),
    });
    m.requirements.validate(&m.key).unwrap();
    assert_eq!(
        super::fragment(&m.fragment, &m.key, &m.requirements),
        Err("PIX1 descriptor layout")
    );
    m.requirements.uses[0].site = 1;
    assert_eq!(m.requirements.validate(&m.key), Err("PIX1 image use"));
}
