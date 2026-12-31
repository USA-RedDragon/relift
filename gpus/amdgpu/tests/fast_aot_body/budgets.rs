use super::*;
use relift_gpu_amdgpu::lower::fast_body::{SlotKey, emit_unit_keyed};

#[path = "unit_clip.rs"]
mod unit_clip;

const UNIT: SlotKey = SlotKey {
    declared: [3, 1],
    reserved: [3, 1],
};

/// SCC1 bypasses only the request. Both workers reach the exports, but
/// the second must have empty masks even after the leader requested slots.
const CODE: &[u32] = &[
    0xbf850002, 0x887c0802, ALLOC, 0xbefe0309, PRIM, 7, 0xbf8cff0f, 0xbefe0400, POS, 0x03020100,
    END,
];

fn unit<'a>(c: &'a Contract<'_>, waves: u32, key: SlotKey) -> Conditional<'a> {
    emit_unit_keyed(c, waves, &USERS, false, None, None, key).unwrap()
}

#[test]
fn all_four_limits_key_both_variants() {
    let c = Contract::check(graph(CODE), tables(0, 1).unwrap()).unwrap();
    for waves in [1, 2] {
        let old = emit(&c, waves, &USERS, false).unwrap();
        let default = unit(&c, waves, SlotKey::default());
        assert_eq!(old.slot_key.declared, [128; 2]);
        assert_eq!(old.slot_key.reserved, [128; 2]);
        assert_eq!(default.compute, old.compute);
        assert_eq!(default.reader, old.reader);
        let mut seen = HashSet::new();
        for key in keys() {
            let m = unit(&c, waves, key);
            assert_eq!(m.slot_key, key);
            assert_eq!(m.waves, waves);
            assert_eq!(m.reader, old.reader);
            assert_eq!(m.scratch_words, old.scratch_words);
            assert_eq!(m.publication_words, old.publication_words);
            assert_ne!(m.compute, old.compute);
            assert!(seen.insert(m.compute), "aliased {key:?}");
        }
    }
}

fn keys() -> [SlotKey; 5] {
    [
        UNIT,
        SlotKey {
            declared: [4, 1],
            ..UNIT
        },
        SlotKey {
            declared: [3, 2],
            ..UNIT
        },
        SlotKey {
            reserved: [4, 1],
            ..UNIT
        },
        SlotKey {
            reserved: [3, 2],
            ..UNIT
        },
    ]
}

#[test]
fn unit_key_rejects_point_and_invalid_bounds() {
    let point = program(false);
    let c = contract(&point);
    assert_eq!(
        emit_unit_keyed(&c, 1, &USERS, false, None, None, UNIT).unwrap_err(),
        "FAST unit slot domain"
    );
    let c = Contract::check(graph(CODE), tables(0, 1).unwrap()).unwrap();
    for invalid in [0, 129, u32::MAX] {
        for axis in 0..2 {
            for declared in [false, true] {
                let mut k = UNIT;
                if declared {
                    k.declared[axis] = invalid;
                } else {
                    k.reserved[axis] = invalid;
                }
                assert_eq!(
                    emit_unit_keyed(&c, 2, &USERS, false, None, None, k).unwrap_err(),
                    "FAST unit slot limit"
                );
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Request {
    Exact,
    ExtraPrimitive,
    ExtraVertex,
    DirtyM0,
    MixedSources,
    PeerExport,
}

const INDEX: u32 = 1 << 10 | 2 << 20;

fn position(i: usize) -> [u32; 4] {
    [X[i], Y[i], 0.25, 1.0].map(f32::to_bits)
}

fn inputs(m: &Conditional<'_>, request: Request) -> [Vec<u32>; 4] {
    let vertices = 3 + u32::from(request == Request::ExtraVertex);
    let primitives = 1 + u32::from(request == Request::ExtraPrimitive);
    let dirty = u32::from(request == Request::DirtyM0) << 10;
    let mixed = u32::from(request == Request::MixedSources) << 12;
    let stride = 32 + 66 * m.rows.len();
    let words = 48 + stride * m.waves as usize;
    let mut abi = vec![0; words];
    abi[34..38].copy_from_slice(&[0x1000, 0, 4, 7]);
    abi[42..48].copy_from_slice(&[1, words as u32, m.waves, 9, 0xc0, m.rows.len() as u32]);
    assert_eq!(m.entry_users, USERS);
    for (worker, row) in abi[48..].chunks_mut(stride).enumerate() {
        let w = worker as u32;
        let active = w == 0 || request == Request::PeerExport;
        row[..10].copy_from_slice(&[127, w, w << 24, 0, 0, w, 0, 0, 511, 511]);
        row[10..19].copy_from_slice(&USERS.map(u32::from));
        row[21..30].copy_from_slice(&[
            if active { (1 << vertices) - 1 } else { 0 },
            0,
            vertices | dirty | mixed,
            0,
            0,
            0,
            0,
            primitives << 12,
            if active { (1 << primitives) - 1 } else { 0 },
        ]);
        for (&(reg, lanes), v) in m.rows.iter().zip(row[32..].as_chunks_mut::<66>().0) {
            v[..2].copy_from_slice(&[lanes as u32, (lanes >> 32) as u32]);
            for (i, word) in v[2..].iter_mut().enumerate() {
                *word = match reg {
                    0..=3 if i < 4 => position(i)[reg as usize],
                    7 => INDEX,
                    _ => CANARY,
                };
            }
        }
    }
    assert_eq!(m.scratch_words as usize, SCRATCH);
    [
        abi,
        vec![CANARY],
        vec![CANARY; m.publication_words as usize],
        vec![0; SCRATCH],
    ]
}

fn check(m: &Conditional<'_>, request: Request, name: &str) {
    assert_eq!(m.publication_words, 901);
    let input = inputs(m, request);
    let done = run(&m.compute, &input, m.waves, None);
    let mut scratch = input[3].clone();
    let mut output = input[2].clone();
    scratch[3] = u32::from(m.waves == 2);
    if matches!(request, Request::Exact | Request::PeerExport) {
        scratch[2] = 1;
        scratch[4] = 1;
        scratch[6] = 3;
        scratch[8] = 1;
        scratch[16..18].copy_from_slice(&[1, INDEX]);
        for i in 0..3 {
            let at = 656 + 5 * i;
            scratch[at] = 15;
            scratch[at + 1..at + 5].copy_from_slice(&position(i));
        }
        if request == Request::PeerExport {
            scratch[1] = 1 << 27;
            scratch[3] = 0;
            scratch[10] = 2 | 4;
        } else {
            for i in 0..3 {
                output[4 * i..4 * i + 4].copy_from_slice(&position(i));
            }
            output[512..515].copy_from_slice(&[0, 1, 2]);
            output[896..901].copy_from_slice(&[3, 1, 0, 0, 0]);
        }
    } else {
        scratch[0] = 1 << 25;
        scratch[10] = 2 | 4 | 8;
    }
    scratch[11] = if request == Request::Exact { 1 } else { 2 };
    if request != Request::Exact {
        assert!(
            !done
                .stores
                .iter()
                .any(|s| (BASE[2]..BASE[3]).contains(&s.addr)),
            "{name}: unexpected publication"
        );
    }
    for (binding, want) in [&input[0], &input[1], &output, &scratch]
        .into_iter()
        .enumerate()
    {
        let got = &done.mem.regions[binding].1;
        assert_eq!(got.len(), want.len() * 4);
        for (i, word) in got.as_chunks::<4>().0.iter().enumerate() {
            assert_eq!(
                u32::from_le_bytes(*word),
                want[i],
                "{name}: binding {binding} word {i}"
            );
        }
    }
    for (ext, words) in [
        ("spv", &m.compute),
        ("abi", &input[0]),
        ("mem", &input[1]),
        ("in", &input[3]),
        ("want", &scratch),
        ("pub", &output),
    ] {
        fixture(name, ext, words);
    }
}

#[test]
fn worker_limits_before_publication() {
    let c = Contract::check(graph(CODE), tables(0, 1).unwrap()).unwrap();
    for waves in [1, 2] {
        for (k, key) in keys().into_iter().enumerate() {
            let m = unit(&c, waves, key);
            for request in [
                Request::Exact,
                Request::ExtraPrimitive,
                Request::ExtraVertex,
                Request::DirtyM0,
                Request::MixedSources,
            ] {
                check(&m, request, &format!("caps{k}_{waves}_{request:?}"));
            }
            if waves == 2 {
                check(&m, Request::PeerExport, &format!("caps{k}_2_PeerExport"));
            }
        }
    }
}
