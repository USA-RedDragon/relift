use Register::{Scalar, Scc, Vector};
use Verdict::{Entry, Proven, Unknown};
use relift_gpu_amdgpu::{
    Isa,
    cfg::Graph,
    lower::{
        Register,
        fast_graph::OrdinaryGraph,
        fast_ready::{Access, Verdict, analyze},
    },
};

const END: u32 = 0xbf810000;
const FULL: u32 = 0xbefe04c1;
const EMPTY: u32 = 0xbefe0480;
const ONE: u32 = 0xbefe0481;
const WRITE: u32 = 0x7e040280;
const READ: u32 = 0x7e140302;
const FIRST: u32 = 0x7e140502;
const NOP: u32 = 0xbf800000;
const ALL: u64 = u64::MAX;

fn inspect(code: &[u32]) -> Result<Vec<Access>, &'static str> {
    let graph = Graph::decode(Isa::Ps5, code).unwrap();
    analyze(&OrdinaryGraph::compare(code, &graph).unwrap(), 7)
}

fn report(code: &[u32]) -> Vec<Access> {
    inspect(code).unwrap()
}

fn at(code: &[u32], word: usize, reg: Register) -> Verdict {
    report(code)
        .into_iter()
        .find(|a| a.word == word && a.register == reg)
        .unwrap()
        .verdict
}

#[test]
fn mulsrc_readiness() {
    let cmp = 0x7d840080;
    for (mul, controls, reg) in [(0x100008f9, 0x0686466a, 106), (0x1000d6f9, 0x8606c603, 107)] {
        assert_eq!(at(&[mul, controls, END], 0, Scalar(reg)), Entry(1));
        assert_eq!(at(&[cmp, mul, controls, END], 1, Scalar(reg)), Proven);
        let skipped = [0xbf840001, cmp, mul, controls, END];
        assert_eq!(at(&skipped, 2, Scalar(reg)), Entry(1));
    }
}

#[test]
fn diamond_requires_both_arms() {
    let mut code = [FULL, 0xbf840002, WRITE, 0xbf820001, WRITE, READ, END];
    assert_eq!(at(&code, 5, Vector(2)), Proven);
    assert_eq!(at(&code, 1, Scc), Entry(1));
    code[4] = NOP;
    assert_eq!(
        at(&code, 5, Vector(2)),
        Entry(ALL),
        "missing arm must require entry"
    );
    code[2] = NOP;
    code[4] = WRITE;
    assert_eq!(at(&code, 5, Vector(2)), Entry(ALL));
}

#[test]
fn subset_survives_only_until_widening() {
    let cmp = [WRITE, 0x7da80f02, READ, END];
    assert_eq!(at(&cmp, 1, Vector(2)), Proven);
    assert_eq!(at(&cmp, 2, Vector(2)), Proven);
    let code = [WRITE, 0xbe902408, READ, FULL, READ, END];
    assert_eq!(at(&code, 2, Vector(2)), Proven);
    assert_eq!(at(&code, 4, Vector(2)), Entry(ALL));
    assert_eq!(at(&[ONE, WRITE, FULL, READ, END], 3, Vector(2)), Entry(!1));
    assert_eq!(
        at(&[FULL, WRITE, EMPTY, FULL, READ, END], 4, Vector(2)),
        Proven
    );
}

#[test]
fn empty_exec_requires_physical_lane_zero() {
    let code = [EMPTY, WRITE, 0xbe900308, FIRST, 0xbe81030a, END];
    assert_eq!(at(&code, 2, Scalar(8)), Entry(1));
    assert_eq!(at(&code, 3, Vector(2)), Entry(1));
    assert_eq!(at(&code, 4, Scalar(10)), Proven);
    assert_eq!(at(&[FIRST, END], 0, Vector(2)), Entry(ALL));
    assert_eq!(at(&[WRITE, 0xbf880001, FIRST, END], 2, Vector(2)), Proven);
    assert_eq!(at(&[WRITE, FIRST, END], 1, Vector(2)), Entry(1));
    let guarded = [ONE, WRITE, 0xbe902408, FIRST, END];
    assert_eq!(at(&guarded, 3, Vector(2)), Proven);
    assert!(
        report(&guarded)
            .iter()
            .any(|a| a.empty_first == Some(Proven))
    );
    let unguarded = [0xbe902408, WRITE, FIRST, END];
    assert_eq!(at(&unguarded, 2, Vector(2)), Entry(1));
    assert!(
        report(&unguarded)
            .iter()
            .any(|a| a.empty_first == Some(Entry(1)))
    );
    assert_eq!(
        at(&[ONE, WRITE, 0xbefe0408, FIRST, END], 3, Vector(2)),
        Entry(!1)
    );
    assert_eq!(
        at(&[EMPTY, WRITE, FULL, READ, END], 3, Vector(2)),
        Entry(ALL)
    );
}

#[test]
fn empty_edge_is_vacuous_until_exec_changes() {
    let code = [0xbf880001, WRITE, READ, FULL, READ, END];
    assert_eq!(at(&code, 2, Vector(2)), Proven);
    assert_eq!(at(&code, 4, Vector(2)), Entry(ALL));
    assert_eq!(at(&[FULL, FIRST, END], 1, Vector(2)), Entry(1));
    assert_eq!(
        at(&[EMPTY, 0xbeff0381, FIRST, END], 2, Vector(2)),
        Entry(1 << 32)
    );
}

#[test]
fn indexed_read_is_not_lane_local() {
    let code = [ONE, WRITE, EMPTY, 0xd760000a, 0x00000902, END];
    assert_eq!(at(&code, 3, Vector(2)), Entry(!1));
    assert_eq!(at(&code, 3, Scalar(4)), Entry(1));
    assert_eq!(
        at(&[FULL, WRITE, 0xd760000a, 0x00000902, END], 2, Vector(2)),
        Proven
    );
}

#[test]
fn aliases_are_read_before_writes() {
    let code = [ONE, 0x7e040302, READ, 0x3e020702, END];
    assert_eq!(at(&code, 1, Vector(2)), Entry(1));
    assert_eq!(at(&code, 2, Vector(2)), Proven);
    assert_eq!(at(&code, 3, Vector(1)), Entry(1));
    let load = [EMPTY, 0xf4080102, 0xfa000010, 0xbe900307, END];
    assert_eq!(at(&load, 1, Scalar(4)), Entry(1));
    assert_eq!(at(&load, 3, Scalar(7)), Proven);
}

#[test]
fn halves_are_independent() {
    let code = [0xbefe0380, READ, 0xbeea0380, 0xbf860000, END];
    for low in [126, 106] {
        let word = if low == 126 { 1 } else { 3 };
        assert_eq!(at(&code, word, Scalar(low)), Proven);
        assert_eq!(at(&code, word, Scalar(low + 1)), Entry(1));
    }
    let carry = [FULL, 0x50140f02, 0xbf860000, END];
    for r in [106, 107] {
        assert_eq!(at(&carry, 1, Scalar(r)), Entry(1));
        assert_eq!(at(&carry, 2, Scalar(r)), Proven);
    }
    assert_eq!(at(&[0xbe902408, 0xbf840000, END], 1, Scc), Proven);
}

#[test]
fn preserve_does_not_define_the_sibling() {
    let mut code = [ONE, 0x7e1402f9, 0x00061401, 0x7e04030a, END];
    assert_eq!(at(&code, 1, Vector(10)), Entry(1));
    assert_eq!(at(&code, 3, Vector(10)), Entry(1));
    code[2] = 0x00060401;
    assert_eq!(at(&code, 3, Vector(10)), Proven);
    code[2] = 0x00061c01;
    assert_eq!(inspect(&code), Err("sdwaUnused"));
}

#[test]
fn message_descriptor_and_exports_require_real_sources() {
    let code = [
        ONE, 0xbf900009, 0xf4240402, 0xfa000010, 0xf8000941, 0x04030201, END,
    ];
    assert_eq!(at(&code, 1, Scalar(124)), Entry(1));
    for r in 4..8 {
        assert_eq!(at(&code, 2, Scalar(r)), Entry(1));
    }
    assert_eq!(at(&code, 4, Vector(1)), Entry(1));
    assert!(
        !report(&code)
            .iter()
            .any(|a| a.word == 4 && a.register == Vector(2))
    );
}

#[test]
fn fail_closed() {
    for (word, why) in [
        (0x7e148502, "effect"),
        (0xbf900001, "observer"),
        (0xbefe2408, "overlap"),
        (0xbeec0380, "register"),
    ] {
        assert_eq!(inspect(&[word, END]), Err(why));
    }
    let bad = [0xbe90036c, 0xbe810310, END];
    assert_eq!(at(&bad, 0, Scalar(108)), Unknown("register"));
    assert_eq!(at(&bad, 1, Scalar(16)), Unknown("prior"));
    for word in [READ, 0xbe902408, 0xbe900308] {
        assert!(
            report(&[word, END])
                .iter()
                .all(|a| !matches!(a.verdict, Unknown(_)))
        );
    }
}

const CARRY: u32 = 0x50040ef9;
const LOW: u32 = 0x06061401;
const HIGH: u32 = 0x06061501;

#[test]
fn carry_preserves_only_the_unselected_bytes() {
    let code = [ONE, CARRY, LOW, READ, CARRY, HIGH, READ, END];
    assert_eq!(at(&code, 1, Vector(2)), Entry(1));
    assert_eq!(at(&code, 3, Vector(2)), Entry(1), "high half still missing");
    assert_eq!(at(&code, 6, Vector(2)), Proven);
    for n in [106, 107] {
        assert_eq!(at(&code, 1, Scalar(n)), Entry(1));
        assert_eq!(at(&code, 4, Scalar(n)), Proven);
    }
    let mut bytes = vec![ONE];
    for index in [2, 0, 3, 1] {
        bytes.extend([CARRY, 0x06061001 | index << 8, READ]);
    }
    bytes.push(END);
    for word in [3, 6, 9] {
        assert_eq!(at(&bytes, word, Vector(2)), Entry(1));
    }
    assert_eq!(at(&bytes, 12, Vector(2)), Proven);
}

#[test]
fn carry_requires_each_lane_on_both_paths() {
    let code = [ONE, CARRY, HIGH, CARRY, LOW, FULL, READ, END];
    assert_eq!(at(&code, 6, Vector(2)), Entry(!1));
    let split = [
        FULL, 0xbf840003, CARRY, LOW, 0xbf820002, CARRY, HIGH, READ, END,
    ];
    assert_eq!(at(&split, 7, Vector(2)), Entry(ALL));
}

#[test]
fn carry_padding_and_legacy_dwords_define_all_bytes() {
    let legacy = report(&[FULL, CARRY, 0x06060601, READ, END]);
    assert_eq!(
        at(&[FULL, CARRY, 0x06060601, READ, END], 3, Vector(2)),
        Proven
    );
    assert!(
        !legacy
            .iter()
            .any(|a| a.word == 1 && a.register == Vector(2))
    );
    for control in [0, 3, 4, 5, 8, 11, 12, 13, 14, 22] {
        let code = [FULL, CARRY, 0x06060001 | control << 8, READ, END];
        assert_eq!(report(&code), legacy);
    }
}

#[test]
fn carry_rejects_reserved_and_unproved_controls() {
    for (control, why) in [
        (7, "sdwaSelector"),
        (28, "sdwaUnused"),
        (38, "sdwaCarryModifier"),
        (70, "sdwaCarryModifier"),
        (134, "sdwaCarryModifier"),
    ] {
        assert_eq!(inspect(&[CARRY, 0x06060001 | control << 8, END]), Err(why));
    }
}
