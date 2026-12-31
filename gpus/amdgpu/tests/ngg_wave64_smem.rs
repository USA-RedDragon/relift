use relift_gpu_amdgpu::lower::{
    NggMaskInput,
    ngg_smem::{Frozen, Reply, Request, prove},
    ngg_wave64_masks,
};

const END: u32 = 0xbf810000;
const WAIT: u32 = 0xbf8cc07f;
const NULL: u32 = 0xfa000000;
const FROZEN: Frozen = Frozen {
    epoch: 4,
    version: 9,
};
const ROOT: &[(u8, u32)] = &[(0, 0x400), (1, 1)];

fn input<'a>(code: &[u32], scalars: &'a [(u8, u32)]) -> NggMaskInput<'a> {
    NggMaskInput {
        start: 0,
        end: code.len() - 1,
        wave_index: 0,
        wave_count: 1,
        exec: 0,
        scc: None,
        vectors: &[],
        scalars,
        broadcast: None,
    }
}

fn exact(q: &Request, data: &[u32]) -> Reply {
    Reply::Exact(q.clone(), data.to_vec())
}

#[test]
fn reached_pair_then_quad_then_buffer() {
    let code = [
        0xf4040200,
        NULL | 4,
        WAIT,
        0xf4080304,
        NULL | 8,
        WAIT,
        0xf4280406,
        0xd61ffffc,
        WAIT,
        END,
    ];
    let wave = input(&code, &[(0, 0x400), (1, 1), (107, 12)]);
    assert_eq!(
        ngg_wave64_masks(&code, wave).err(),
        Some("NGG mask scalar operation")
    );
    let mut nodes = Vec::new();
    let proofs = prove(&code, &[wave], FROZEN, |q| {
        nodes.push(q.node);
        assert_eq!(q.path, (0..=q.node).collect::<Vec<_>>());
        assert_eq!((q.frozen, q.exec), (FROZEN, 0));
        match q.node {
            0 => {
                assert_eq!((q.address, q.bytes, q.offset), (0x1_0000_0404, 8, None));
                exact(q, &[0x800, 2])
            }
            2 => {
                assert_eq!((q.address, q.bytes, q.base), (0x2_0000_0808, 16, 8));
                exact(q, &[0xc00, 0x40003, 6, 0x30000000])
            }
            4 => {
                assert_eq!(q.address, 0x3_0000_0c08, "wrong reached buffer address");
                assert_eq!((q.bytes, q.base, q.dst), (16, 12, 16));
                assert_eq!(q.source, [0xc00, 0x40003, 6, 0x30000000]);
                assert_eq!((q.offset, q.immediate), (Some((107, 12)), -4));
                exact(q, &[31, 41, 59, 26])
            }
            _ => panic!(),
        }
    })
    .unwrap();
    assert_eq!(nodes, [0, 2, 4]);
    assert_eq!(proofs[0].path(), &[0, 1, 2, 3, 4, 5, 6]);
    assert_eq!(
        [16, 17, 18, 19].map(|s| proofs[0].scalar(s)),
        [31, 41, 59, 26].map(Some)
    );
}

#[test]
fn skipped_load_never_asks() {
    let code = [0xbf850003, 0xf4000200, NULL, WAIT, END];
    let mut wave = input(&code, &[]);
    wave.scc = Some(true);
    let p = prove(&code, &[wave], FROZEN, |_| panic!()).unwrap();
    assert_eq!(p[0].path(), &[0, 3]);
    assert_eq!(p[0].scalar(8), None);
    wave.scc = Some(false);
    assert_eq!(
        prove(&code, &[wave], FROZEN, |_| panic!()).err(),
        Some("NGG SMEM undefined source")
    );
}

#[test]
fn widths_and_aliasing() {
    for op in 0..=4 {
        for kind in [0, 8] {
            let code = [0xf4000000 | ((kind + op) << 18), NULL, WAIT, END];
            let wave = input(&code, &[(0, 0x400), (1, 0), (2, 64), (3, 0x30000000)]);
            let values: Vec<_> = (1..=1 << op).collect();
            let p = prove(&code, &[wave], FROZEN, |q| {
                assert_eq!((q.address, q.bytes), (0x400, 4 << op));
                exact(q, &values)
            })
            .unwrap();
            for (s, x) in values.iter().enumerate() {
                assert_eq!(p[0].scalar(s as u8), Some(*x));
            }
        }
    }
}

#[test]
fn waves_share_bytes_not_keys() {
    let code = [0xf4040200, 0x08000000, WAIT, END];
    for (delta, data, expected) in [
        (0, [7, 9], None),
        (4, [9, 13], None),
        (8, [12, 15], None),
        (4, [8, 13], Some("NGG SMEM inconsistent snapshot")),
    ] {
        let shifted = [(0, 0x200), (1, 0), (4, delta)];
        let mut a = input(&code, &[(0, 0x200), (1, 0), (4, 0)]);
        a.wave_count = 2;
        let b = NggMaskInput {
            wave_index: 1,
            scalars: &shifted,
            ..a
        };
        let mut seen = Vec::new();
        let p = prove(&code, &[a, b], FROZEN, |q| {
            seen.push((q.wave_index, q.address));
            if q.wave_index == 0 {
                exact(q, &[7, 9])
            } else {
                exact(q, &data)
            }
        });
        assert_eq!(seen, [(0, 0x200), (1, 0x200 + u64::from(delta))]);
        assert_eq!(p.as_ref().err().copied(), expected);
        if let Ok(p) = p {
            assert_eq!(p[0].scalar(9), Some(9));
            assert_eq!(p[1].scalar(9), Some(data[1]));
        }
        assert_eq!(
            prove(&code, &[a, a], FROZEN, |_| panic!()).err(),
            Some("NGG SMEM wave set")
        );
    }
}

#[test]
fn exec_zero_still_issues_and_waited_value_selects_the_arm() {
    let code = [
        0xf4000200,
        NULL,
        WAIT,
        0xbf0d8008,
        0xbf850003,
        0xf4000240,
        NULL | 4,
        WAIT,
        END,
    ];
    let wave = input(&code, ROOT);
    for bit in [0, 1] {
        let mut issued = Vec::new();
        let p = prove(&code, &[wave], FROZEN, |q| {
            assert_eq!(q.exec, 0);
            issued.push(q.node);
            if q.node == 0 {
                exact(q, &[bit])
            } else {
                exact(q, &[42])
            }
        })
        .unwrap();
        assert_eq!(p[0].scalar(8), Some(bit));
        if bit == 0 {
            assert_eq!(issued, [0, 4]);
            assert_eq!(p[0].scalar(9), Some(42));
        } else {
            assert_eq!(issued, [0]);
            assert_eq!(p[0].scalar(9), None);
        }
    }
}

#[test]
fn answer_must_match() {
    let code = [0xf4000200, NULL, WAIT, END];
    let waves = [input(&code, ROOT)];
    let failure = |reply: fn(&Request) -> Reply| prove(&code, &waves, FROZEN, reply).err();
    assert_eq!(failure(|_| Reply::Missing), Some("NGG SMEM missing answer"));
    assert_eq!(failure(|_| Reply::Refused("unmapped")), Some("unmapped"));
    assert_eq!(failure(|q| exact(q, &[])), Some("NGG SMEM answer size"));
    assert_eq!(failure(|q| exact(q, &[0, 1])), Some("NGG SMEM answer size"));
    for field in 0..8 {
        let p = prove(&code, &waves, FROZEN, |q| {
            let mut key = q.clone();
            match field {
                0 => key.frozen.epoch += 1,
                1 => key.frozen.version += 1,
                2 => key.wave_index += 1,
                3 => key.path.clear(),
                4 => key.node += 1,
                5 => key.address += 4,
                6 => key.bytes += 4,
                _ => key.source[1] += 1,
            }
            exact(&key, &[1])
        });
        assert_eq!(
            p.err(),
            Some(if field < 2 {
                "NGG SMEM stale answer"
            } else {
                "NGG SMEM answer mismatch"
            })
        );
    }
    assert_eq!(
        prove(
            &code,
            &waves,
            Frozen {
                version: 0,
                ..FROZEN
            },
            |_| panic!()
        )
        .err(),
        Some("NGG SMEM missing snapshot")
    );
}

#[test]
fn address_failures_before_request() {
    let check = |op, offset, scalars: &[(u8, u32)], reason| {
        let code = [op, offset, WAIT, END];
        assert_eq!(
            prove(&code, &[input(&code, scalars)], FROZEN, |_| panic!()).err(),
            Some(reason)
        );
    };
    check(0xf4000200, NULL | 2, ROOT, "NGG SMEM alignment");
    check(0xf4000200, NULL, &[(0, 1), (1, 0)], "NGG SMEM alignment");
    check(
        0xf4000200,
        NULL | 0x1ffffc,
        ROOT,
        "NGG SMEM negative offset",
    );
    check(
        0xf4040200,
        NULL,
        &[(0, 0xfffffffc), (1, 0xffff)],
        "NGG SMEM address wrap",
    );
    check(
        0xf4000200,
        NULL,
        &[(0, 0), (1, 0x10000)],
        "NGG SMEM address wrap",
    );
    check(0xf4000200, 0xf8000000, ROOT, "NGG SMEM offset source");
    check(0xf4040240, NULL, ROOT, "NGG SMEM destination");
    check(0xf4200201, NULL, ROOT, "NGG SMEM base");
    let mut desc = [(0, 0x400), (1, 0x40000), (2, 4), (3, 0x30000000)];
    check(0xf4280200, NULL | 4, &desc, "NGG SMEM buffer out of range");
    desc[3].1 = 0;
    check(0xf4200200, NULL, &desc, "NGG SMEM descriptor controls");
    desc[3].1 = 0x30000000;
    desc[1].1 |= 1 << 30;
    check(0xf4200200, NULL, &desc, "NGG SMEM descriptor controls");
}

#[test]
fn pending_is_not_a_value_or_a_free_destination() {
    for (suffix, reason) in [
        (&[END][..], "NGG SMEM unwaited"),
        (&[WAIT | 0x100, END], "NGG SMEM unwaited"),
        (&[WAIT | 0x80, END], "NGG SMEM invalid wait"),
        (&[0xf4000304, NULL, END], "NGG SMEM unwaited"),
        (&[0xf4000300, 0x12000000, END], "NGG SMEM unwaited"),
        (&[0xbe8a0308, END], "NGG SMEM unwaited"),
        (&[0xbe8a0408, END], "NGG SMEM unwaited"),
        (&[0xbe890381, WAIT, END], "NGG SMEM destination overlap"),
        (
            &[0xf4000240, NULL, WAIT, END],
            "NGG SMEM destination overlap",
        ),
    ] {
        let code = [&[0xf4040200, NULL][..], suffix].concat();
        let mut calls = 0;
        let p = prove(&code, &[input(&code, ROOT)], FROZEN, |q| {
            calls += 1;
            exact(q, &[0x800, 0])
        });
        assert_eq!(p.err(), Some(reason));
        assert_eq!(calls, 1);
    }
    let code = [
        0xf4040200,
        NULL,
        0xf4000280,
        NULL | 8,
        WAIT,
        0xbe890381,
        END,
    ];
    let p = prove(&code, &[input(&code, ROOT)], FROZEN, |q| {
        if q.node == 0 {
            exact(q, &[2, 3])
        } else {
            exact(q, &[4])
        }
    })
    .unwrap();
    assert_eq!([8, 9, 10].map(|s| p[0].scalar(s)), [2, 1, 4].map(Some));
}
