use relift_gpu_amdgpu::lower::{
    NggMaskInput, NggMaskProof,
    ngg_offen::{Reply, Request, prove, prove_indexed},
    ngg_smem::{self, Frozen},
};

const WAIT: u32 = 0xbf8c3f70;
const END: u32 = 0xbf810000;
const ARGS: u32 = 0x80020401;
const X1: u32 = 0xe0302000;
const X3: u32 = 0xe03c2000;
const X4_BOTH: u32 = 0xe0383000;
const USHORT: u32 = 0xe0282000;
const B4: u32 = 0xe00c2000;
const T4: u32 = 0xe8031000;
const BASE: u64 = 0x1_0000_0100;
const OWNER: Frozen = Frozen {
    epoch: 7,
    version: 2,
};
const ID: u32 = 0xfac;
const RAW: u32 = 3 << 28;

type Quad = [(u8, u32); 4];
fn desc(stride: u32, count: u32, policy: u32) -> Quad {
    [(8, 0x100), (9, stride << 16 | 1), (10, count), (11, policy)]
}
fn wave<'a>(scalars: &'a Quad, vectors: &'a [(u8, [u32; 64])]) -> NggMaskInput<'a> {
    NggMaskInput {
        wave_index: 0,
        wave_count: 1,
        start: 0,
        end: 3,
        exec: 1,
        scc: None,
        scalars,
        vectors,
        broadcast: None,
    }
}
fn one(
    op: u32,
    q: &Quad,
    value: u32,
    read: impl FnMut(&Request) -> Reply,
) -> Result<[u32; 4], &'static str> {
    let vectors = [(1, [value; 64])];
    let input = wave(q, &vectors);
    let p = prove_indexed(&[op, ARGS, WAIT, END], &[input], OWNER, |_| panic!(), read)?;
    Ok([4, 5, 6, 7].map(|r| p[0].vector(r, 0).unwrap_or(u32::MAX)))
}
fn echoed(q: &Request) -> Reply {
    Reply::Exact(q.clone(), (q.address - BASE) as u32 + 100)
}
fn lanes(p: &NggMaskProof, lane: u8) -> [Option<u32>; 4] {
    [4, 5, 6, 7].map(|r| p.vector(r, lane))
}

#[test]
fn indexed_stride_offset_partial_exec() {
    let code = [X4_BOTH | 4, ARGS, WAIT, END];
    let q = desc(16, 3, 0);
    let mut idx = [u32::MAX; 64];
    let mut offset = [1; 64];
    idx[2] = 1;
    idx[63] = 3;
    offset[2] = 4;
    offset[63] = 0;
    let vectors = [(1, idx), (2, offset), (4, [77; 64])];
    let input = NggMaskInput {
        exec: 4 | (1 << 63),
        ..wave(&q, &vectors)
    };
    assert!(prove(&code, &[input], OWNER, |_| panic!(), |_| panic!()).is_err());
    let mut addresses = Vec::new();
    let p = prove_indexed(
        &code,
        &[input],
        OWNER,
        |_| panic!(),
        |r| {
            assert_eq!((r.lane, r.index, r.offset, r.immediate), (2, Some(1), 4, 4));
            assert_eq!(
                r.address,
                BASE + 24 + 4 * r.component as u64,
                "wrong indexed stride address"
            );
            addresses.push(r.address);
            echoed(r)
        },
    )
    .unwrap();
    assert_eq!(addresses, [BASE + 24, BASE + 28]);
    assert_eq!(lanes(&p[0], 2), [124, 128, 0, 0].map(Some));
    assert_eq!(lanes(&p[0], 63), [Some(0); 4]);
    assert_eq!(lanes(&p[0], 0), [Some(77), None, None, None]);
}

#[test]
fn component_bounds_each_mode() {
    let none = u32::MAX;
    assert_eq!(
        one(X3, &desc(8, 2, 0), 1, echoed).unwrap(),
        [108, 112, 0, none]
    );
    assert_eq!(
        one(X3, &desc(8, 2, 1 << 28), 0, echoed).unwrap(),
        [100, 104, 108, none]
    );
    assert_eq!(
        one(X3, &desc(8, 2, 1 << 28), 2, |_| panic!()).unwrap(),
        [0, 0, 0, none]
    );
    assert_eq!(
        one(X1, &desc(4, 0, 2 << 28), 1, |_| panic!()).unwrap()[0],
        0
    );
    assert_eq!(
        one(X1, &desc(4, 1, 2 << 28), 1, |_| panic!()).err(),
        Some("NGG buffer unproved word span")
    );
    assert_eq!(
        one(X3, &desc(1, 12, RAW), 4, echoed).unwrap(),
        [104, 108, 0, none]
    );
    assert_eq!(one(X1, &desc(0, 4, RAW), u32::MAX, echoed).unwrap()[0], 100);
    assert_eq!(
        one(X1, &desc(16, 3, 0), u32::MAX, |_| panic!()).unwrap()[0],
        0
    );
}

#[test]
fn unsigned_half_and_shared_snapshot() {
    let q = desc(2, 2, 0);
    let a = NggMaskInput {
        wave_count: 2,
        ..wave(&q, &[(1, [0; 64])])
    };
    let b = NggMaskInput {
        wave_index: 1,
        vectors: &[(1, [1; 64])],
        ..a
    };
    let code = [USHORT, ARGS, WAIT, END];
    let run = |delta: u32| {
        prove_indexed(
            &code,
            &[a, b],
            OWNER,
            |_| panic!(),
            |r| {
                assert_eq!(r.address, BASE);
                Reply::Exact(r.clone(), 0xffee1234 ^ (delta * r.wave_index))
            },
        )
    };
    let p = run(0).unwrap();
    assert_eq!(p[0].vector(4, 0), Some(0x1234));
    assert_eq!(p[1].vector(4, 0), Some(0xffee));
    assert_eq!(run(1).err(), Some("NGG OFFEN inconsistent snapshot"));
    assert_eq!(one(USHORT, &q, 2, |_| panic!()).unwrap()[0], 0);
    assert_eq!(
        one(USHORT, &desc(2, 1, 0), 0, |_| panic!()).err(),
        Some("NGG buffer unproved word span")
    );
}

#[test]
fn loaded_format_waited_and_swizzled_channels() {
    let mut code = [0xf4080200, 0xfa000000, 0xbf8cc07f, B4, ARGS, WAIT, END];
    let input = NggMaskInput {
        end: 6,
        scalars: &[(0, 0x500), (1, 0)],
        ..wave(&[(8, 0); 4], &[(1, [1; 64])])
    };
    let fetch = |q: &ngg_smem::Request| {
        ngg_smem::Reply::Exact(
            q.clone(),
            vec![
                0x100,
                0x40001,
                2,
                (28 << 12) | 5 | (4 << 3) | (1 << 6) | (6 << 9),
            ],
        )
    };
    let p = prove_indexed(&code, &[input], OWNER, fetch, |r| {
        assert_eq!(r.address, BASE + 4);
        Reply::Exact(r.clone(), 0xfffe8000)
    })
    .unwrap();
    assert_eq!(lanes(&p[0], 0), [0xfffffffe, 0xffff8000, 1, 0].map(Some));
    let loaded = |number: u32| {
        prove_indexed(
            &code,
            &[input],
            OWNER,
            |q| ngg_smem::Reply::Exact(q.clone(), vec![0x100, 0x40001, 2, (number << 12) | ID]),
            |r| {
                assert_eq!(number, 24);
                Reply::Exact(r.clone(), 0x7fff8000)
            },
        )
    };
    assert_eq!(
        lanes(&loaded(24).unwrap()[0], 0),
        [F_NEG, F_ONE, 0, F_ONE].map(Some)
    );
    assert_eq!(loaded(127).err(), Some("NGG buffer unsupported format"));
    code[2] = WAIT;
    assert_eq!(
        prove_indexed(&code, &[input], OWNER, fetch, |_| panic!()).err(),
        Some("NGG SMEM unwaited")
    );
}

#[test]
fn typed_element_conversion_and_oob() {
    let q = desc(1, 8, RAW | (20 << 12) | ID);
    let load = |f: u32, w: u32| {
        one(T4 | (f << 19), &q, 4, |r| {
            assert_eq!((r.address, r.index, r.offset), (BASE + 4, None, 4));
            Reply::Exact(r.clone(), w)
        })
        .unwrap()
    };
    assert_eq!(load(56, 0xff00ff00), [0, 0x3f800000, 0, 0x3f800000]);
    assert_eq!(
        load(57, 0x807f0081),
        [0xbf800000, 0, 0x3f800000, 0xbf800000]
    );
    assert_eq!(load(60, 0xfedcba98), [0x98, 0xba, 0xdc, 0xfe]);
    assert_eq!(load(22, 0x80000000), [0x80000000, 0, 0, 0]);
    let q = desc(1, 8, RAW | (20 << 12) | (1 << 9) | 4 | (5 << 3) | (6 << 6));
    assert_eq!(one(T4 | (64 << 19), &q, 4, |_| panic!()).unwrap(), [0; 4]);
    let q = desc(16, 2, (74 << 12) | ID);
    assert_eq!(one(B4, &q, 1, echoed).unwrap(), [116, 120, 124, 0x3f800000]);
    assert_eq!(one(B4, &q, 2, |_| panic!()).unwrap(), [0; 4]);
}

#[test]
fn refuse_bad_controls_and_sources() {
    assert_eq!(
        one(B4, &desc(4, 2, ID), 0, |_| panic!()).err(),
        Some("NGG buffer unsupported format")
    );
    assert_eq!(
        one(B4, &desc(4, 2, (20 << 12) | 2), 0, |_| panic!()).err(),
        Some("NGG buffer reserved selector")
    );
    for (op, q) in [
        (USHORT | 1, desc(4, 2, 0)),
        (X1, desc(0x8004, 2, 0)),
        (X1, desc(4, 2, RAW)),
        (X1, desc(4, 2, 1 << 23)),
        (T4 | (56 << 19) | 0x4000, desc(1, 4, RAW | ID)),
        (T4 | (127 << 19), desc(1, 4, RAW | ID)),
    ] {
        assert!(one(op, &q, 0, |_| panic!()).is_err());
    }
    let q = desc(4, 1, 0);
    let input = wave(&q, &[(1, [0; 64])]);
    for args in [ARGS, ARGS | 255] {
        assert!(
            prove_indexed(
                &[X4_BOTH, args, WAIT, END],
                &[input],
                OWNER,
                |_| panic!(),
                |_| panic!()
            )
            .is_err()
        );
    }
    assert_eq!(
        one(X1, &q, 0, |r| {
            let mut key = r.clone();
            key.index = None;
            Reply::Exact(key, 1)
        })
        .err(),
        Some("NGG OFFEN answer mismatch")
    );
    assert_eq!(
        prove_indexed(
            &[X1, ARGS, X1, 0x80020804, WAIT, END],
            &[NggMaskInput { end: 5, ..input }],
            OWNER,
            |_| panic!(),
            echoed
        )
        .err(),
        Some("NGG OFFEN unwaited")
    );
}
#[test]
fn mixed_reads_share_one_snapshot() {
    let code = [
        0xe0301000,
        ARGS,
        X1,
        0x80020501,
        0xe0002000,
        0x80020601,
        0xe8011000 | (60 << 19),
        0x80020701,
        WAIT,
        END,
    ];
    let q = desc(1, 8, RAW | (20 << 12) | ID);
    let input = NggMaskInput {
        end: 9,
        ..wave(&q, &[(1, [4; 64])])
    };
    let run = |different: bool| {
        prove_indexed(
            &code,
            &[input],
            OWNER,
            |_| panic!(),
            |r| {
                assert_eq!(r.address, BASE + 4);
                Reply::Exact(r.clone(), 0x76543210 ^ u32::from(different && r.dst == 7))
            },
        )
    };
    let p = run(false).unwrap();
    assert_eq!(
        lanes(&p[0], 0),
        [0x76543210, 0x76543210, 0x76543210, 0x10].map(Some)
    );
    assert_eq!(p[0].vector(8, 0), Some(0x32));
    assert_eq!(run(true).err(), Some("NGG OFFEN inconsistent snapshot"));
}

#[test]
fn packed_and_wide_elements() {
    let q = desc(1, 8, RAW | (20 << 12) | ID);
    assert_eq!(
        one(T4 | (14 << 19), &q, 2, |r| {
            assert_eq!(r.address, BASE);
            Reply::Exact(r.clone(), 0xff001122)
        })
        .unwrap(),
        [0, 0x3f800000, 0, 0]
    );
    let q = desc(16, 2, (77 << 12) | ID);
    assert_eq!(one(B4, &q, 1, echoed).unwrap(), [116, 120, 124, 128]);
    let q = desc(1, 15, RAW | (20 << 12) | ID);
    assert_eq!(one(T4 | (77 << 19), &q, 0, |_| panic!()).unwrap(), [0; 4]);
    let q = desc(4, 2, (20 << 12) | ID);
    assert_eq!(one(B4 | 4, &q, 0, |_| panic!()).unwrap(), [0; 4]);
    let q = desc(4, 2, (1 << 28) | (20 << 12) | ID);
    assert_eq!(one(B4 | 4, &q, 0, echoed).unwrap(), [104, 0, 0, 1]);
}
const F_ONE: u32 = 0x3f800000;
const F_NEG: u32 = 0xbf800000;

fn formatted(number: u32, data: u64) -> [u32; 4] {
    let q = desc(8, 1, (number << 12) | ID);
    let result = one(B4, &q, 0, |r| {
        assert_eq!(r.address, BASE + 4 * r.component as u64);
        Reply::Exact(r.clone(), (data >> (32 * r.component)) as u32)
    })
    .expect("frozen format missing");
    assert_eq!(one(B4, &q, 1, |_| panic!()).unwrap(), [0; 4]);
    result
}

#[test]
fn normalized_halfwords() {
    assert_eq!(formatted(24, 0x80018000), [F_NEG, F_NEG, 0, F_ONE]);
    assert_eq!(formatted(8, 0xffff), [0xb8000100, 0, 0, F_ONE]);
    assert_eq!(formatted(7, 1), [0x37800080, 0, 0, F_ONE]);
    assert_eq!(formatted(23, 0xffff0000), [0, F_ONE, 0, F_ONE]);
    assert_eq!(
        formatted(65, 0xffff_7fff_0001_0000),
        [0, 0x37800080, 0x3effff00, F_ONE]
    );
    assert_eq!(
        formatted(66, 0x7fff_0001_0000_ffff),
        [0xb8000100, 0, 0x38000100, F_ONE]
    );
    let q = desc(1, 7, RAW | (65 << 12) | ID);
    assert_eq!(one(B4, &q, 0, |_| panic!()).unwrap(), [0; 4]);
}

#[test]
fn packed_field_order_and_signs() {
    let high = 1 | (511 << 10) | (1023 << 20) | (2 << 30);
    let low = 2 | (1 << 2) | (511 << 12) | (1023 << 22);
    assert_eq!(formatted(54, high), [1, 511, 1023, 2]);
    assert_eq!(formatted(48, low), [2, 1, 511, 1023]);
    assert_eq!(formatted(55, high), [1, 511, u32::MAX, u32::MAX - 1]);
    assert_eq!(formatted(49, low), [u32::MAX - 1, 1, 511, u32::MAX]);
    assert_eq!(
        formatted(50, high),
        [0x3a802008, 0x3effbff0, F_ONE, 0x3f2aaaab]
    );
    assert_eq!(
        formatted(44, low),
        [0x3f2aaaab, 0x3a802008, 0x3effbff0, F_ONE]
    );
    assert_eq!(formatted(51, high), [0x3b004020, F_ONE, 0xbb004020, F_NEG]);
    assert_eq!(formatted(45, low), [F_NEG, 0x3b004020, F_ONE, 0xbb004020]);
    let min = 512 | (513 << 10) | (3 << 30);
    assert_eq!(formatted(51, min), [F_NEG, F_NEG, 0, F_NEG]);
    assert_eq!(formatted(51, 1 << 30), [0, 0, 0, F_ONE]);
    assert_eq!(formatted(50, 3 << 30), [0, 0, 0, F_ONE]);
}

#[test]
fn normalized_issue_mask_and_swizzle() {
    let q = desc(4, 1, (50 << 12) | 7 | (6 << 3) | (4 << 6) | (1 << 9));
    let mut idx = [1; 64];
    idx[33] = 0;
    let vectors = [(1, idx), (4, [77; 64])];
    let input = NggMaskInput {
        exec: 2 | (1 << 33),
        ..wave(&q, &vectors)
    };
    let proof = prove_indexed(
        &[B4, ARGS, WAIT, END],
        &[input],
        OWNER,
        |_| panic!(),
        |r| {
            assert_eq!((r.lane, r.address), (33, BASE));
            Reply::Exact(r.clone(), (1 << 30) | (1023 << 20) | 1)
        },
    )
    .unwrap();
    assert_eq!(
        lanes(&proof[0], 33),
        [0x3eaaaaab, F_ONE, 0x3a802008, F_ONE].map(Some)
    );
    assert_eq!(lanes(&proof[0], 1), [0, 0, 0, F_ONE].map(Some));
    assert_eq!(lanes(&proof[0], 0), [Some(77), None, None, None]);
}

#[test]
fn typed_fixed_order_and_zero_fill() {
    for sel in [ID, 0x977, 0x041, 0x6da] {
        let q = desc(1, 16, RAW | (75 << 12) | sel);
        for (f, expected) in [
            (20, [100, 0, 0, 0]),
            (62, [100, 104, 0, 0]),
            (72, [100, 104, 108, 0]),
            (75, [100, 104, 108, 112]),
        ] {
            let op = T4 | (f << 19);
            assert_eq!(one(op, &q, 0, echoed), Ok(expected));
            assert_eq!(one(op, &q, 16, |_| panic!()), Ok([0; 4]));
        }
    }
}

#[test]
fn typed_identity_and_format_refusals() {
    let bound = RAW | (20 << 12);
    let load = |f: u32, policy: u32| one(T4 | (f << 19), &desc(1, 4, policy), 0, |_| panic!());
    assert_eq!(
        one(T4 | (24 << 19), &desc(1, 4, bound | ID), 0, |r| {
            Reply::Exact(r.clone(), 0x0001ffff)
        })
        .unwrap(),
        [0xb8000100, 0x38000100, 0, 0]
    );
    assert_eq!(
        one(T4 | (8 << 19), &desc(1, 4, bound | 4), 2, |r| {
            assert_eq!(r.address, BASE);
            Reply::Exact(r.clone(), 0x80000001)
        })
        .unwrap(),
        [F_NEG, 0, 0, 0]
    );
    assert_eq!(
        one(T4 | (50 << 19), &desc(1, 4, bound | 5), 0, |r| {
            Reply::Exact(r.clone(), 0x400003ff)
        })
        .unwrap(),
        [F_ONE, 0, 0, 0x3eaaaaab]
    );
    assert_eq!(load(50, RAW | ID), Err("NGG MTBUF unbound descriptor"));
    assert_eq!(load(20, RAW | ID), Err("NGG MTBUF unbound descriptor"));
    for number in [9, 25, 46, 52, 67, 127] {
        let q = desc(4, 1, ID | (number << 12));
        assert_eq!(
            one(B4, &q, 0, |_| panic!()),
            Err("NGG buffer unsupported format")
        );
    }
}
