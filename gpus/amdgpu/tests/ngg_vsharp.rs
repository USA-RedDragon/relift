use relift_gpu_amdgpu::{
    Isa,
    cfg::Graph,
    lower::ngg_vsharp::{IssuedWave, ReadyVsharp, prove_built_vsharp},
};

const BUILD: [u32; 10] = [
    0x8f948408, 0x9010840a, 0xbe910380, 0x8f968210, 0x8715ff15, 65535, 0x8815ff15, 65536,
    0xbe9703ff, 0x30000000,
];
const LOAD: [u32; 2] = [0xf428060a, 0x161ffffc];
const USERS: [u32; 4] = [0x10000014, 0, 256, 12];
const EXPECT: [u32; 4] = [0x140, 0x10001, 64, 0x30000000];

fn graph(prefix: &[u32], load: &[u32]) -> Graph {
    Graph::decode(Isa::Ps5, &[prefix, load, &[0xbf810000]].concat()).unwrap()
}

fn issue(path: &[usize]) -> IssuedWave<'_> {
    IssuedWave {
        path,
        wave: 1,
        waves: 2,
        epoch: 7,
        version: 8,
        users: &USERS,
        ready: EXPECT.map(Some),
    }
}

fn prove(g: &Graph) -> Result<ReadyVsharp<'_>, &'static str> {
    let site = g.nodes.len() - 2;
    let path = (0..=site).collect::<Vec<_>>();
    prove_built_vsharp(g, site, Some(&issue(&path)))
}

#[test]
fn exact_issued_quad() {
    for load in [LOAD, [0xe03c1000, 0x80050a07], [0xe0001000, 0x80050a07]] {
        let g = graph(&BUILD, &load);
        let proof = prove(&g).unwrap();
        assert_eq!(proof.words(), EXPECT);
        assert_eq!(
            proof.writers(),
            [(0, 0), (5, 0), (3, 0), (6, 0)],
            "wrong reaching writers"
        );
        assert_eq!(proof.register(), 20);
    }
    let mut scratch = BUILD;
    scratch[4] = 0x876a15ff;
    scratch[6] = 0x8815ff6a;
    assert_eq!(prove(&graph(&scratch, &LOAD)).unwrap().words(), EXPECT);
}

#[test]
fn partial_overwrites() {
    let bad = |code: &[u32]| assert!(prove(&graph(code, &LOAD)).is_err());
    bad(&[&BUILD[..3], &BUILD[8..], &BUILD[3..8]].concat());
    bad(&[&BUILD[..4], &BUILD[6..8], &BUILD[4..6], &BUILD[8..]].concat());
    bad(&[&BUILD[..8], &[0xbe970380], &BUILD[8..]].concat());
    bad(&[&BUILD[..1], &[0xbe950381], &BUILD[1..]].concat());
    bad(&[&BUILD[..2], &BUILD[3..]].concat());
    bad(&[&[0x7e140502], &BUILD[..]].concat());
    bad(&[&BUILD[..], &BUILD[8..]].concat());
    for (at, word) in [
        (2, 0xbe910381),
        (5, 65534),
        (7, 0x40010000),
        (9, 0x20000000),
    ] {
        let mut changed = BUILD;
        changed[at] = word;
        bad(&changed);
    }
}

#[test]
fn witness_and_bounds() {
    let g = graph(&BUILD, &LOAD);
    let path = [0, 1, 2, 3, 4, 5, 6, 7];
    let mut w = issue(&path);
    assert!(prove_built_vsharp(&g, 7, None).is_err());
    let proof = prove_built_vsharp(&g, 7, Some(&w)).unwrap();
    proof.validate(&g, 7, &path, 1, 7, 8).unwrap();
    assert!(
        proof
            .validate(&graph(&BUILD, &LOAD), 7, &path, 1, 7, 8)
            .is_err()
    );
    assert!(proof.validate(&g, 7, &path[1..], 1, 7, 8).is_err());
    assert!(proof.validate(&g, 7, &path, 0, 7, 8).is_err());
    assert!(proof.validate(&g, 7, &path, 1, 8, 8).is_err());
    assert!(proof.validate(&g, 7, &path, 1, 7, 9).is_err());
    w.ready[2] = None;
    assert!(prove_built_vsharp(&g, 7, Some(&w)).is_err());
    w.ready[2] = Some(65);
    assert!(prove_built_vsharp(&g, 7, Some(&w)).is_err());
    w.ready = EXPECT.map(Some);
    w.users = &[0x10000014, 0x1000, 256];
    assert_eq!(
        prove_built_vsharp(&g, 7, Some(&w)).unwrap_err(),
        "V# base overflow"
    );
    w.users = &[0xffffffff, 0xfff, 256];
    assert_eq!(
        prove_built_vsharp(&g, 7, Some(&w)).unwrap_err(),
        "V# extent"
    );
    let mut overflow = BUILD;
    overflow[3] = 0x8f96bf10;
    assert_eq!(
        prove(&graph(&overflow, &LOAD)).unwrap_err(),
        "V# count overflow"
    );
    w.users = &USERS[..1];
    assert!(prove_built_vsharp(&g, 7, Some(&w)).is_err());
}

#[test]
fn issued_path_only() {
    let g = graph(&[&BUILD[..], &[0xbf850001, 0xbe940380]].concat(), &LOAD);
    let path = [0, 1, 2, 3, 4, 5, 6, 7, 9];
    let proof = prove_built_vsharp(&g, 9, Some(&issue(&path))).unwrap();
    let other = (0..=9).collect::<Vec<_>>();
    assert!(proof.validate(&g, 9, &other, 1, 7, 8).is_err());
    assert!(prove(&g).is_err());
    assert!(prove_built_vsharp(&g, 9, Some(&issue(&path[1..]))).is_err());
    let copy = [&[0xbe8c0308, 0xbe8d0309, 0x8f94840c], &BUILD[1..]].concat();
    assert_eq!(prove(&graph(&copy, &LOAD)).unwrap().words(), EXPECT);
    let pair = [
        &[0xbe8c0408, 0xbe8e040a, 0x8f94840c, 0x9010840e],
        &BUILD[2..],
    ]
    .concat();
    assert_eq!(prove(&graph(&pair, &LOAD)).unwrap().words(), EXPECT);
    let swapped = [&[0xbe8c0309, 0xbe8d0308, 0x8f94840c], &BUILD[1..]].concat();
    assert_eq!(prove(&graph(&swapped, &LOAD)).unwrap_err(), "V# user pair");
}

#[test]
fn restored_policy_is_not_a_fresh_proof() {
    let code = [&BUILD[..], &LOAD, &[0xbe970380], &BUILD[8..]].concat();
    let g = graph(&code, &LOAD);
    let first = (0..=7).collect::<Vec<_>>();
    let later = (0..=10).collect::<Vec<_>>();
    let proof = prove_built_vsharp(&g, 7, Some(&issue(&first))).unwrap();
    assert!(proof.validate(&g, 10, &later, 1, 7, 8).is_err());
    assert_eq!(
        prove(&g).err(),
        Some("V# policy overwrite"),
        "restored policy accepted"
    );
}

#[test]
fn pending_is_not_an_origin() {
    for wait in [0xbf800000, 0xbf8a0000, 0xbf8cc17f, 0xbf8cc07f] {
        let code = [&[0xf4000404, 0xfa000000, wait], &BUILD[..]].concat();
        assert_eq!(prove(&graph(&code, &LOAD)).is_ok(), wait == 0xbf8cc07f);
    }
    let code = [&[0xf4000284, 0xfa000000, 0xbf8cc07f], &BUILD[..]].concat();
    assert!(prove(&graph(&code, &LOAD)).is_err());
}
