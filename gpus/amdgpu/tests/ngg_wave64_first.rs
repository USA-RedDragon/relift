use relift_gpu_amdgpu::lower::{
    NggMaskInput, ngg_offen,
    ngg_smem::{Frozen, Reply, first, prove},
};

const END: u32 = 0xbf810000;
const WAIT: u32 = 0xbf8cc07f;
const FIRST: u32 = 0x7e14050a;
const SHIFT: u32 = 0x8f0b820a;
const LOAD: u32 = 0xf4240400;
const S11: u32 = 0x16000000;
const VIEW: Frozen = Frozen {
    epoch: 9,
    version: 5,
};
const DESC: &[(u8, u32)] = &[(0, 0x400), (1, 0), (2, 256), (3, 0x30000000)];

fn wave(code: &[u32]) -> NggMaskInput<'static> {
    NggMaskInput {
        wave_index: 0,
        wave_count: 1,
        start: 0,
        end: code.len() - 1,
        exec: 1,
        scc: Some(true),
        vectors: &[],
        scalars: DESC,
        broadcast: None,
    }
}

const JOIN: &[u32] = &[
    0xbf850002, 0x36140e8f, 0xbf820001, 0x7e140302, 0xbefe0404, FIRST, 0xbefe04c1, SHIFT, LOAD,
    S11, WAIT, END,
];

#[test]
fn issued_arm_and_first_active_lane_choose_buffer_address() {
    let mut and = [30; 64];
    and[35] = 21;
    let mut mov = [31; 64];
    mov[35] = 13;
    let vectors = [(7, and), (2, mov), (10, [23; 64])];
    let scalars = [DESC, &[(4, 0), (5, 8 | 4096)]].concat();
    let a = NggMaskInput {
        wave_count: 2,
        exec: (1 << 2) | (1 << 35) | (1 << 44),
        scc: Some(false),
        scalars: &scalars,
        vectors: &vectors,
        ..wave(JOIN)
    };
    let b = NggMaskInput {
        wave_index: 1,
        scc: Some(true),
        ..a
    };
    let mut issued = Vec::new();
    let p = prove(JOIN, &[a, b], VIEW, |q| {
        let (offset, address) = [(20, 0x414), (52, 0x434)][q.wave_index as usize];
        assert_eq!(q.address, address, "wrong first-active address");
        assert_eq!(
            (q.offset, q.bytes, q.exec),
            (Some((11, offset)), 8, u64::MAX)
        );
        issued.push(q.wave_index);
        Reply::Exact(q.clone(), vec![offset, offset + 1])
    })
    .unwrap();
    assert_eq!(issued, [0, 1]);
    assert_eq!(p[0].path(), &[0, 1, 2, 4, 5, 6, 7, 8, 9, 10]);
    assert_eq!(p[1].path(), &[0, 3, 4, 5, 6, 7, 8, 9, 10]);
    for (proof, value) in p.iter().zip([5, 13]) {
        assert_eq!(proof.vector(10, 0), Some(23));
        assert_eq!(proof.vector(10, 35), Some(value));
        assert_eq!(proof.scalar(10), Some(value));
        assert_eq!(proof.scalar(17), Some(4 * value + 1));
    }
}

#[test]
fn reactivated_lane_needs_its_own_old_value() {
    let scalars = [DESC, &[(4, 1), (5, 0)]].concat();
    let vectors = [(2, [13; 64]), (10, [23; 64])];
    let mut a = NggMaskInput {
        exec: 2,
        scalars: &scalars,
        vectors: &vectors,
        ..wave(JOIN)
    };
    let p = prove(JOIN, &[a], VIEW, |q| {
        assert_eq!(q.address, 0x45c);
        Reply::Exact(q.clone(), vec![37, 39])
    })
    .unwrap();
    assert_eq!(p[0].scalar(16), Some(37));
    a.vectors = &vectors[..1];
    assert_eq!(
        prove(JOIN, &[a], VIEW, |_| panic!()).err(),
        Some("NGG undefined mask source")
    );
    let empty = [DESC, &[(4, 0), (5, 0)]].concat();
    a.scalars = &empty;
    assert_eq!(
        prove(JOIN, &[a], VIEW, |_| panic!()).err(),
        Some("NGG empty first lane")
    );
}

#[test]
fn first_lane_and_waited_mulk_feed_both_add_forms() {
    let code = [
        0xf4200200, 0xfa000000, WAIT, 0xd746000a, 0x04180902, FIRST, 0x90098208, 0xb8090004,
        0x810b090a, LOAD, S11, WAIT, 0x810c0a90, 0x810b090c, LOAD, S11, WAIT, END,
    ];
    let scalars = [DESC, &[(4, 2)]].concat();
    let vectors = [(2, [3; 64]), (6, [4; 64])];
    let a = NggMaskInput {
        exec: 1 << 63,
        scalars: &scalars,
        vectors: &vectors,
        ..wave(&code)
    };
    let mut addresses = Vec::new();
    let p = prove(&code, &[a], VIEW, |q| {
        addresses.push(q.address);
        Reply::Exact(q.clone(), vec![20; q.bytes / 4])
    })
    .unwrap();
    assert_eq!(addresses, [0x400, 0x424, 0x434]);
    assert_eq!(p[0].scalar(9), Some(20));
    assert_eq!(p[0].scalar(10), Some(16));
    assert_eq!(p[0].scalar(11), Some(52));
}

const STORE: u32 = 0xd8340004;
const READ: u32 = 0xd8d80004;
const SYNC: u32 = 0xbf8a0000;
const VM_ONLY: u32 = 0xbf8c3f70;
const DS: &[u32] = &[
    STORE, 0x0100, WAIT, SYNC, READ, 0x0a000002, WAIT, FIRST, 0x850a800a, SHIFT, LOAD, S11, WAIT,
    END,
];

#[test]
fn two_waves_observe_one_ordered_lds_image() {
    let v0 = [(0, [0; 64]), (1, [5; 64]), (2, [4; 64]), (10, [77; 64])];
    let v1 = [(0, [4; 64]), (1, [13; 64]), (2, [0; 64])];
    let a = NggMaskInput {
        wave_count: 2,
        exec: 1 << 35,
        vectors: &v0,
        ..wave(DS)
    };
    let b = NggMaskInput {
        wave_index: 1,
        exec: 1 << 63,
        vectors: &v1,
        ..a
    };
    let mut addresses = Vec::new();
    let group = first::prove(DS, &[a, b], VIEW, None, |q| {
        assert_eq!(q.path, (0..=8).collect::<Vec<_>>());
        addresses.push(q.address);
        Reply::Exact(q.clone(), vec![9, 17])
    })
    .unwrap();
    assert_eq!(addresses, [0x434, 0x414], "wrong retired LDS addresses");
    assert_eq!(group.waves[0].vector(10, 0), Some(77));
    assert_eq!(group.waves[0].vector(10, 35), Some(13));
    assert_eq!(group.waves[1].vector(10, 63), Some(5));
    assert_eq!(group.waves[1].scalar(17), Some(17));
    assert_eq!(group.reads.len(), 2);
    for (index, r) in group.reads.iter().enumerate() {
        assert_eq!(
            (
                r.writer.node,
                r.write_wait,
                r.barrier,
                r.reader.node,
                r.read_wait
            ),
            (0, 1, 2, 3, 4)
        );
        assert_eq!((r.writer.wave, r.reader.wave), [(1, 0), (0, 1)][index]);
        assert_eq!((r.writer.lane, r.reader.lane), [(63, 35), (35, 63)][index]);
        assert_eq!((r.byte, r.value), [(8, 13), (4, 5)][index]);
    }
    assert_eq!(
        first::prove(DS, &[a], VIEW, None, |_| panic!()).err(),
        Some("NGG LDS wave set")
    );
    let duplicate = NggMaskInput { vectors: &v0, ..b };
    assert_eq!(
        first::prove(DS, &[a, duplicate], VIEW, None, |_| panic!()).err(),
        Some("NGG LDS conflicting writers")
    );
}

#[test]
fn only_the_taken_store_supplies_both_waves() {
    let mut code = vec![0xbf850003];
    code.extend_from_slice(DS);
    let v = [(0, [4; 64]), (1, [13; 64]), (2, [4; 64])];
    let a = NggMaskInput {
        wave_count: 2,
        vectors: &v,
        ..wave(&code)
    };
    let b = NggMaskInput {
        wave_index: 1,
        scc: Some(false),
        ..a
    };
    let group = first::prove(&code, &[a, b], VIEW, None, |q| {
        assert_eq!(q.address, [0x434, 0x400][q.wave_index as usize]);
        Reply::Exact(q.clone(), vec![7, 8])
    })
    .unwrap();
    assert_eq!(&group.waves[0].path()[..2], &[0, 3]);
    assert_eq!(&group.waves[1].path()[..4], &[0, 1, 2, 3]);
    assert_eq!(group.reads.len(), 2);
    for read in group.reads {
        assert_eq!((read.writer.wave, read.writer.node, read.value), (1, 1, 13));
    }
    let skip = NggMaskInput {
        scc: Some(true),
        ..b
    };
    assert_eq!(
        first::prove(&code, &[a, skip], VIEW, None, |_| panic!()).err(),
        Some("NGG LDS missing writer")
    );
}

#[test]
fn only_issued_lanes_write_and_cselect_can_choose_zero() {
    let mut addr = [0; 64];
    addr[63] = 504;
    let mut data = [5; 64];
    data[63] = 31;
    let v = [(0, addr), (1, data), (2, addr)];
    let a = NggMaskInput {
        exec: 1 | (1 << 63),
        scc: Some(false),
        vectors: &v,
        ..wave(DS)
    };
    let g = first::prove(DS, &[a], VIEW, None, |q| {
        assert_eq!(q.address, 0x400);
        Reply::Exact(q.clone(), vec![9, 17])
    })
    .unwrap();
    assert_eq!(g.waves[0].scalar(11), Some(0));
    assert_eq!(g.waves[0].vector(10, 63), Some(31));
    assert_eq!(g.reads[1].byte, 508);
    addr[0] = 504;
    let v = [(0, [0; 64]), (1, data), (2, addr)];
    let inactive = NggMaskInput {
        exec: 1,
        vectors: &v,
        ..a
    };
    assert_eq!(
        first::prove(DS, &[inactive], VIEW, None, |_| panic!()).err(),
        Some("NGG LDS missing writer")
    );
}

fn refused(code: &[u32], address: u32, expected: &str) {
    let v = [(0, [address; 64]), (1, [5; 64]), (2, [address; 64])];
    let a = NggMaskInput {
        vectors: &v,
        ..wave(code)
    };
    assert_eq!(
        first::prove(code, &[a], VIEW, None, |_| panic!()).err(),
        Some(expected)
    );
}

#[test]
fn reject_unordered_unwaited_or_unaddressable_lds() {
    for (at, word, why) in [
        (0, READ, "NGG LDS read before barrier"),
        (2, VM_ONLY, "NGG LDS unwaited write"),
        (3, WAIT, "NGG LDS missing barrier"),
        (4, STORE, "NGG LDS write after barrier"),
        (6, VM_ONLY, "NGG LDS unwaited read"),
        (6, WAIT | 0x100, "NGG LDS unwaited read"),
        (0, STORE | 0x10000, "NGG LDS controls"),
        (4, READ | 0x10000, "NGG LDS controls"),
        (0, STORE | 0x20000, "NGG LDS controls"),
        (4, READ | 0x20000, "NGG LDS controls"),
    ] {
        let mut code = DS.to_vec();
        code[at] = word;
        refused(&code, 0, why);
    }
    for address in [1, 508, u32::MAX] {
        refused(DS, address, "NGG LDS address");
    }
    let mut code = vec![0xbf850004];
    code.extend_from_slice(DS);
    refused(&code, 0, "NGG mask crossing edge");
    let mut early = vec![READ, 0x0a000002, WAIT];
    early.extend_from_slice(DS);
    refused(&early, 0, "NGG LDS read before barrier");
}

const OFFEN: u32 = 0xe0301000;

#[test]
fn combined_loads_share_every_word_across_waves_and_phases() {
    let mut code = vec![0xf4200200, 0xfa000000, OFFEN, 0x80000103, VM_ONLY];
    code.extend_from_slice(DS);
    let v0 = [(0, [0; 64]), (2, [4; 64]), (3, [0; 64])];
    let v1 = [(0, [4; 64]), (2, [0; 64]), (3, [4; 64])];
    let a = NggMaskInput {
        wave_count: 2,
        vectors: &v0,
        ..wave(&code)
    };
    let b = NggMaskInput {
        wave_index: 1,
        vectors: &v1,
        exec: 1 << 63,
        ..a
    };
    let mut issued = Vec::new();
    let mut vm = |q: &ngg_offen::Request| {
        assert_eq!(q.address, [0x400, 0x404][q.wave_index as usize]);
        assert_eq!(q.lane, [0, 63][q.wave_index as usize]);
        ngg_offen::Reply::Exact(q.clone(), [5, 13][q.wave_index as usize])
    };
    let group = first::prove(&code, &[a, b], VIEW, Some(&mut vm), |q| {
        issued.push((q.wave_index, q.address));
        Reply::Exact(q.clone(), vec![5; q.bytes / 4])
    })
    .unwrap();
    assert_eq!(issued, [(0, 0x400), (1, 0x400), (0, 0x434), (1, 0x414)]);
    assert_eq!(group.waves[0].vector(10, 0), Some(13));
    assert_eq!(group.waves[1].vector(10, 63), Some(5));
    assert_eq!(
        first::prove(&code, &[a, b], VIEW, Some(&mut vm), |q| Reply::Exact(
            q.clone(),
            vec![6]
        ))
        .err(),
        Some("NGG OFFEN inconsistent snapshot")
    );
    let mut no_wait = code.clone();
    no_wait[4] = WAIT;
    assert_eq!(
        first::prove(&no_wait, &[a, b], VIEW, Some(&mut vm), |q| Reply::Exact(
            q.clone(),
            vec![5]
        ))
        .err(),
        Some("NGG OFFEN unwaited")
    );
}

#[test]
fn vm_wait_after_barrier_retires_only_its_own_wave() {
    let mut code = vec![OFFEN, 0x80000203, STORE, 0x0100, WAIT, SYNC, VM_ONLY];
    code.extend_from_slice(&DS[4..]);
    let v0 = [(0, [0; 64]), (1, [5; 64]), (3, [8; 64])];
    let v1 = [(0, [4; 64]), (1, [13; 64]), (3, [12; 64])];
    let a = NggMaskInput {
        wave_count: 2,
        vectors: &v0,
        ..wave(&code)
    };
    let b = NggMaskInput {
        wave_index: 1,
        vectors: &v1,
        ..a
    };
    let mut vm =
        |q: &ngg_offen::Request| ngg_offen::Reply::Exact(q.clone(), [4, 0][q.wave_index as usize]);
    let group = first::prove(&code, &[a, b], VIEW, Some(&mut vm), |q| {
        assert_eq!(q.address, [0x434, 0x414][q.wave_index as usize]);
        Reply::Exact(q.clone(), vec![23, 24])
    })
    .unwrap();
    assert_eq!(group.waves[0].vector(2, 0), Some(4));
    assert_eq!(group.waves[1].vector(2, 0), Some(0));
    code[6] = WAIT;
    assert_eq!(
        first::prove(&code, &[a, b], VIEW, Some(&mut vm), |_| panic!()).err(),
        Some("NGG OFFEN unwaited")
    );
    code[1] = 0x80000a03;
    let v = [(0, [0; 64]), (1, [5; 64]), (2, [0; 64]), (3, [8; 64])];
    let wave = NggMaskInput {
        vectors: &v,
        ..wave(&code)
    };
    assert_eq!(
        first::prove(&code, &[wave], VIEW, Some(&mut vm), |_| panic!()).err(),
        Some("NGG LDS pending VM destination")
    );
}

#[test]
fn formatted_channel_supplies_lds_then_scalar_offset() {
    for (op, hi, count, policy, addr, index, raw) in [
        (
            0xe00c2000,
            0x40000,
            2,
            (28 << 12) | 5 | (4 << 3) | (1 << 6) | (6 << 9),
            1,
            Some(1),
            0x00058000,
        ),
        (
            0xe8031000 | (60 << 19),
            0x10000,
            8,
            0x30000fac,
            4,
            None,
            0xdeadbe05,
        ),
    ] {
        let mut code = vec![op, 0x80020403, VM_ONLY];
        code.extend_from_slice(DS);
        code[4] = 0x0400;
        let scalars = [DESC, &[(8, 0x800), (9, hi), (10, count), (11, policy)]].concat();
        let v = [(0, [0; 64]), (2, [0; 64]), (3, [addr; 64])];
        let a = NggMaskInput {
            vectors: &v,
            scalars: &scalars,
            ..wave(&code)
        };
        let mut vm = |q: &ngg_offen::Request| {
            assert_eq!((q.index, q.address, q.component), (index, 0x804, 0));
            ngg_offen::Reply::Exact(q.clone(), raw)
        };
        let result = first::prove(&code, &[a], VIEW, Some(&mut vm), |q| {
            assert_eq!(q.address, 0x414);
            Reply::Exact(q.clone(), vec![17, 19])
        })
        .unwrap();
        assert_eq!(result.reads[0].value, 5);
        assert_eq!(result.waves[0].scalar(17), Some(19));
    }
}
