use relift_gpu_amdgpu::lower::{
    NggMaskInput, NggMaskProof,
    ngg_offen::{Reply, Request, prove as combined},
    ngg_smem::{self, Frozen},
    ngg_wave64_masks,
};

const END: u32 = 0xbf810000;
const WAIT: u32 = 0xbf8c3f70;
const X1: u32 = 0xe0301000;
const X2: u32 = 0xe0341000;
const X3: u32 = 0xe03c1000;
const X4: u32 = 0xe0381000;
const OPERANDS: u32 = 0x80020401;
const OWNER: Frozen = Frozen {
    epoch: 2,
    version: 9,
};
const DESC: [(u8, u32); 4] = [(8, 0x100), (9, 0x10001), (10, 24), (11, 0x30000000)];
const BASE: u64 = 0x1_0000_0100;

fn wave(end: usize, exec: u64, vectors: &[(u8, [u32; 64])]) -> NggMaskInput<'_> {
    NggMaskInput {
        wave_index: 0,
        wave_count: 1,
        start: 0,
        end,
        exec,
        scc: None,
        vectors,
        scalars: &DESC,
        broadcast: None,
    }
}

fn prove(
    code: &[u32],
    waves: &[NggMaskInput<'_>],
    owner: Frozen,
    answer: impl FnMut(&Request) -> Reply,
) -> Result<Vec<NggMaskProof>, &'static str> {
    combined(code, waves, owner, |_| panic!(), answer)
}

#[test]
fn scalar_and_vector_share_snapshot_and_wait_independently() {
    let mut code = [0xf4200304, 0xfa000004, X1, OPERANDS, WAIT, 0xbf8cc07f, END];
    let input = wave(6, 1, &[(1, [4; 64])]);
    let scalar = |q: &ngg_smem::Request| {
        assert_eq!(q.address, BASE + 4);
        ngg_smem::Reply::Exact(q.clone(), vec![105])
    };
    let p = combined(&code, &[input], OWNER, scalar, echo).unwrap();
    assert_eq!((p[0].scalar(12), p[0].vector(4, 0)), (Some(105), Some(105)));
    assert_eq!(
        combined(&code, &[input], OWNER, scalar, |q| Reply::Exact(
            q.clone(),
            104
        ))
        .err(),
        Some("NGG OFFEN inconsistent snapshot")
    );
    code[5] = WAIT;
    assert_eq!(
        combined(&code, &[input], OWNER, scalar, echo).err(),
        Some("NGG SMEM unwaited")
    );
    code[4] = 0xbf8cc07f;
    code[5] = 0xbf8cc07f;
    assert_eq!(
        combined(&code, &[input], OWNER, scalar, echo).err(),
        Some("NGG OFFEN unwaited")
    );
}

#[test]
fn scalar_quad_must_retire_before_issue() {
    let mut code = [0xf4080200, 0xfa000000, WAIT, X1, OPERANDS, WAIT, END];
    let input = NggMaskInput {
        scalars: &[(0, 0x500), (1, 0)],
        ..wave(6, 1, &[(1, [0; 64])])
    };
    let scalar =
        |q: &ngg_smem::Request| ngg_smem::Reply::Exact(q.clone(), vec![0x100, 1, 24, 0x30000000]);
    assert_eq!(
        combined(&code, &[input], OWNER, scalar, |_| panic!()).err(),
        Some("NGG SMEM unwaited")
    );
    code[2] = 0xbf8cc07f;
    let p = combined(&code, &[input], OWNER, scalar, echo).unwrap();
    assert_eq!(p[0].vector(4, 0), Some(101));
}

fn echo(q: &Request) -> Reply {
    Reply::Exact(q.clone(), (q.address - BASE) as u32 + 101)
}

#[test]
fn alias_half_oob_and_changed_exec() {
    let code = [X4 | 4, 0x80020404, 0xbefe0480, WAIT, END];
    let mut offset = [3; 64];
    offset[1] = 0;
    offset[63] = 12;
    let vectors = [(4, offset), (5, [51; 64]), (6, [61; 64]), (7, [71; 64])];
    let input = wave(4, 2 | (1 << 63), &vectors);
    assert!(ngg_wave64_masks(&code, input).is_err());
    let mut issued = Vec::new();
    let proofs = prove(&code, &[input], OWNER, |q| {
        assert_eq!(
            q.address,
            BASE + 4 + u64::from(q.offset) + 4 * q.component as u64,
            "wrong OFFEN byte address"
        );
        assert_eq!(&*q.path, &[0]);
        assert_eq!(q.source, [0x100, 0x10001, 24, 0x30000000]);
        assert_eq!(
            (q.exec, q.base, q.dst, q.vaddr, q.width, q.immediate),
            (input.exec, 8, 4, 4, 4, 4)
        );
        issued.push((q.lane, q.component, q.address - BASE));
        echo(q)
    })
    .unwrap();
    assert_eq!(
        issued,
        [
            (1, 0, 4),
            (1, 1, 8),
            (1, 2, 12),
            (1, 3, 16),
            (63, 0, 16),
            (63, 1, 20)
        ]
    );
    let p = &proofs[0];
    assert_eq!(p.exec(), 0);
    for (lane, expected) in [
        (1, [105, 109, 113, 117]),
        (63, [117, 121, 0, 0]),
        (0, [3, 51, 61, 71]),
    ] {
        assert_eq!([4, 5, 6, 7].map(|v| p.vector(v, lane)), expected.map(Some));
    }
}

#[test]
fn empty_untaken_and_outside_do_not_ask() {
    let code = [X1, OPERANDS, END];
    let empty = wave(2, 0, &[(4, [23; 64])]);
    let p = prove(
        &code,
        &[NggMaskInput {
            scalars: &[],
            ..empty
        }],
        OWNER,
        |_| panic!(),
    )
    .unwrap();
    assert_eq!(p[0].vector(4, 1), Some(23));
    let skipped = [0xbf850002, X1, OPERANDS, END];
    let p = prove(
        &skipped,
        &[NggMaskInput {
            scc: Some(true),
            ..wave(3, 1, &[])
        }],
        OWNER,
        |_| panic!(),
    )
    .unwrap();
    assert_eq!(p[0].path(), &[0, 2]);
    let mut desc = DESC;
    desc[2].1 = 19;
    let p = prove(
        &[X2, OPERANDS, WAIT, END],
        &[NggMaskInput {
            scalars: &desc,
            ..wave(3, 1, &[(1, [16; 64])])
        }],
        OWNER,
        |_| panic!(),
    )
    .unwrap();
    assert_eq!((p[0].vector(4, 0), p[0].vector(5, 0)), (Some(0), Some(0)));
}

#[test]
fn widths_and_waited_use() {
    let mut desc = DESC;
    desc[1].1 = 1;
    for (op, width) in [(X1, 1), (X2, 2), (X3, 3), (X4, 4)] {
        let code = [op, OPERANDS, WAIT, 0x7e120304, END];
        let p = prove(
            &code,
            &[NggMaskInput {
                scalars: &desc,
                ..wave(4, 1, &[(1, [4; 64])])
            }],
            OWNER,
            echo,
        )
        .unwrap();
        assert_eq!(p[0].vector(9, 0), Some(105));
        for k in 0..4 {
            assert_eq!(
                p[0].vector(4 + k, 0),
                (k < width).then_some(105 + 4 * u32::from(k))
            );
        }
    }
}

#[test]
fn disjoint_lanes_can_target_the_same_register() {
    let code = [X1, OPERANDS, 0xbefe0482, X1, OPERANDS, WAIT, END];
    let mut offsets = [0; 64];
    offsets[1] = 8;
    let vectors = [(1, offsets), (4, [93; 64])];
    let mut requests = Vec::new();
    let p = prove(&code, &[wave(6, 1, &vectors)], OWNER, |q| {
        requests.push((q.path.to_vec(), q.exec, q.lane));
        echo(q)
    })
    .unwrap();
    assert_eq!(requests, [(vec![0], 1, 0), (vec![0, 1, 2], 2, 1)]);
    assert_eq!(
        [0, 1, 2].map(|lane| p[0].vector(4, lane)),
        [Some(101), Some(109), Some(93)]
    );
}

#[test]
fn validate_lanes_before_request_and_wait_for_zero_results() {
    let code = [X1, OPERANDS, END];
    let mut offsets = [0; 64];
    offsets[63] = 3;
    assert_eq!(
        prove(
            &code,
            &[wave(2, 1 | (1 << 63), &[(1, offsets)])],
            OWNER,
            |_| panic!()
        )
        .err(),
        Some("NGG OFFEN alignment")
    );
    assert_eq!(
        prove(&code, &[wave(2, 1, &[(1, [24; 64])])], OWNER, |_| panic!()).err(),
        Some("NGG OFFEN unwaited")
    );
    let mut desc = DESC;
    desc[0].1 = u32::MAX - 3;
    desc[1].1 = 0xffff;
    assert_eq!(
        prove(
            &code,
            &[NggMaskInput {
                scalars: &desc,
                ..wave(2, 1, &[(1, [0; 64])])
            }],
            OWNER,
            |_| panic!()
        )
        .err(),
        Some("NGG OFFEN address wrap")
    );
}

#[test]
fn pending_sources_and_overwrites() {
    let vectors = [(1, [0; 64]), (4, [1; 64])];
    for (tail, reason) in [
        (&[][..], "NGG OFFEN unwaited"),
        (&[0x7e120304], "NGG OFFEN unwaited"),
        (&[0xbf8cc07f, 0x7e120304], "NGG OFFEN unwaited"),
        (&[WAIT | 1], "NGG OFFEN unwaited"),
        (&[WAIT | 0x4000], "NGG OFFEN unwaited"),
        (&[0x7e080280], "NGG OFFEN destination overlap"),
        (&[X1, 0x80020501], "NGG OFFEN destination overlap"),
        (&[X1, 0x80020904], "NGG OFFEN unwaited"),
        (&[WAIT | 0x80], "NGG SMEM invalid wait"),
    ] {
        let code = [&[X2, OPERANDS][..], tail, &[END]].concat();
        let mut issued = Vec::new();
        assert_eq!(
            prove(&code, &[wave(code.len() - 1, 1, &vectors)], OWNER, |q| {
                issued.push(q.address);
                echo(q)
            })
            .err(),
            Some(reason)
        );
        assert_eq!(issued, [BASE, BASE + 4]);
    }
}

#[test]
fn waves_share_words_but_not_answers() {
    let code = [X2, OPERANDS, WAIT, END];
    let a = NggMaskInput {
        wave_count: 2,
        ..wave(3, 1, &[(1, [0; 64])])
    };
    let b = NggMaskInput {
        wave_index: 1,
        vectors: &[(1, [4; 64])],
        ..a
    };
    let p = prove(&code, &[a, b], OWNER, echo).unwrap();
    assert_eq!(
        (p[0].vector(5, 0), p[1].vector(4, 0), p[1].vector(5, 0)),
        (Some(105), Some(105), Some(109))
    );
    assert_eq!(
        prove(&code, &[a, b], OWNER, |q| if q.wave_index == 1 {
            Reply::Exact(q.clone(), 99)
        } else {
            echo(q)
        })
        .err(),
        Some("NGG OFFEN inconsistent snapshot")
    );
    assert_eq!(
        prove(&code, &[a, b], OWNER, |q| {
            let mut key = q.clone();
            key.wave_index = 0;
            echo(&key)
        })
        .err(),
        Some("NGG OFFEN answer mismatch")
    );
    assert_eq!(
        prove(&code, &[a], OWNER, |_| panic!()).err(),
        Some("NGG SMEM wave set")
    );
}

#[test]
fn answer_contract() {
    let code = [X1, OPERANDS, WAIT, END];
    let check =
        |f: fn(&Request) -> Reply| prove(&code, &[wave(3, 1, &[(1, [0; 64])])], OWNER, f).err();
    assert_eq!(check(|_| Reply::Missing), Some("NGG OFFEN missing answer"));
    assert_eq!(check(|_| Reply::Refused("not pinned")), Some("not pinned"));
    assert_eq!(
        check(|q| {
            let mut k = q.clone();
            k.frozen.version += 1;
            echo(&k)
        }),
        Some("NGG OFFEN stale answer")
    );
    assert_eq!(
        check(|q| {
            let mut k = q.clone();
            k.path = vec![1].into();
            echo(&k)
        }),
        Some("NGG OFFEN answer mismatch")
    );
}

#[test]
fn refuse_before_read() {
    let check = |op, args, hi, policy, offset| {
        let mut desc = DESC;
        desc[1].1 = hi;
        desc[3].1 = policy;
        prove(
            &[op, args, WAIT, END],
            &[NggMaskInput {
                scalars: &desc,
                ..wave(3, 1, &[(1, [offset; 64])])
            }],
            OWNER,
            |_| panic!(),
        )
        .err()
    };
    for (op, args) in [
        (X1 | 0x2000, OPERANDS),
        (X1 ^ 0x1000, OPERANDS),
        (X1, OPERANDS | 0x01000000),
        (X1, OPERANDS | 0x00800000),
        (X1 | 0x4000, OPERANDS),
    ] {
        assert_eq!(
            check(op, args, 0, 0x30000000, 0),
            Some("NGG OFFEN controls")
        );
    }
    for (hi, policy) in [(0x20000, 0x30000000), (0x80000000, 0x30000000), (0, 0)] {
        assert_eq!(
            check(X1, OPERANDS, hi, policy, 0),
            Some("NGG OFFEN descriptor controls")
        );
    }
    assert_eq!(
        check(X4, 0x8002fe01, 0, 0x30000000, 0),
        Some("NGG OFFEN registers")
    );
    assert_eq!(
        check(X1, OPERANDS, 0, 0x30000000, 1),
        Some("NGG OFFEN alignment")
    );
    assert_eq!(
        check(X1 | 4, OPERANDS, 0, 0x30000000, u32::MAX - 3),
        Some("NGG OFFEN offset overflow")
    );
}
