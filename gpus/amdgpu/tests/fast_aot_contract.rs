use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::{Graph, WaveSize};
use relift_gpu_amdgpu::lower::Register::{Scalar as S, Scc, Vector as V};
use relift_gpu_amdgpu::lower::fast_aot::{Contract, Controls, Obligation, access};
use relift_gpu_amdgpu::lower::fast_graph::OrdinaryGraph;
use std::collections::BTreeMap;

const END: u32 = 0xbf810000;
const ALLOC: u32 = 0xbf900009;
const PRIM: u32 = 0xf8000941;
const POS: u32 = 0xf80008cf;

fn graph(words: &[u32]) -> OrdinaryGraph<'_> {
    let decoded = Graph::decode(Isa::Ps5, words).unwrap();
    OrdinaryGraph::compare(words, &decoded).unwrap()
}

#[test]
fn dense_slots_and_descriptor_policy() {
    let words = [
        0xbf850003, ALLOC, PRIM, 7, 0xbf820001, 0xbf920000, POS, 0x06050403, END,
    ];
    let g = graph(&words);
    let rows = access(&g, 9).unwrap();
    assert_eq!(access(&g, 0).unwrap(), rows);
    assert_eq!(access(&g, 32).unwrap(), rows);
    for invalid in [0_u32.wrapping_sub(1), 33] {
        assert_eq!(access(&g, invalid).unwrap_err(), "FAST user count");
    }
    assert_eq!(g.map(), [0, 1, 2, 4, 6, 8]);
    assert_eq!(rows.len(), g.map().len());
    assert_eq!(rows[0].read, [Scc].into());
    assert_eq!(rows[1].read, [S(124)].into());
    assert_eq!(rows[2].read, [S(126), S(127), V(7)].into());
    assert_eq!(
        rows[4].read,
        [S(126), S(127), V(3), V(4), V(5), V(6)].into()
    );
    let words = [0xf4200402, 0xfa000010, END];
    assert_eq!(
        access(&graph(&words), 9).unwrap()[0].read,
        [S(4), S(5), S(6), S(7)].into()
    );
}

const FULL: u32 = 0xbefe04c1;
const NOP: u32 = 0xbf800000;
const BARRIER: u32 = 0xbf8a0000;
const BODY: [u32; 14] = [
    FULL, 0xbf850002, 0xd8340000, 0x00000504, BARRIER, 0xd8d80000, 0x06000004, 0x887c1110, ALLOC,
    PRIM, 7, POS, 0x03020100, END,
];
const R1: u32 = 0x002c0007;
const R2: u32 = (1 << 19) | 18;

type Table = BTreeMap<u32, u32>;

fn sh() -> Table {
    [(0xc8, 0), (0xc9, 0), (0x8a, R1), (0x8b, R2)].into()
}

fn ctx() -> Table {
    [
        (0x1b1, 128),
        (0x1c3, 4),
        (0x207, 0),
        (0x1c2, 1),
        (0x2d3, 128),
        (0x2e4, 0),
    ]
    .into()
}

fn controls(sh: &Table, ctx: &Table) -> Result<Controls, &'static str> {
    Controls::from_tables(2, WaveSize::Wave64, sh, ctx)
}

fn contract(words: &[u32]) -> Result<Contract<'_>, String> {
    Contract::check(graph(words), controls(&sh(), &ctx()).unwrap())
}

#[test]
fn branches_leave_explicit_obligations() {
    let c = contract(&BODY).unwrap();
    assert_eq!(c.graph().original(), BODY);
    assert_eq!(c.controls().users(), 9);
    assert_eq!(c.limits().lds_words, 128);
    assert_eq!(c.limits().vgprs, 8);
    assert_eq!(c.limits().sgprs, 18);
    assert_eq!(c.barrier(), Some(3));
    assert_eq!(c.open().request, 6);
    assert_eq!(c.open().exports.len(), 2);
    assert_eq!(
        c.open().entry,
        [Scc, S(16), S(17), V(0), V(1), V(2), V(3), V(4), V(5), V(7)].into()
    );
    assert_eq!(c.access().len(), c.graph().map().len());
    for need in [
        Obligation::EntryValues,
        Obligation::LaneReadiness,
        Obligation::CounterRetirement,
        Obligation::AllocationVisibility,
        Obligation::PhysicalSlots,
        Obligation::WaveMembership,
        Obligation::DirectPointDraw,
    ] {
        assert!(c.open().required.contains(&need));
    }
}

#[test]
fn exec_dominates_all_uses_or_both_halves_are_required() {
    for prefix in [
        &[0xbf850001][..],
        &[0xbe90047e],
        &[0xbe90037f],
        &[0xbe9003fc],
        &[0xbe902408],
        &[0xbf880000],
        &[0x7e140302],
        &[0x7e140502],
        &[0x7da80f02],
        &[0xbefe047e],
    ] {
        let words = [prefix, &BODY].concat();
        let c = contract(&words).unwrap();
        for r in [S(126), S(127)] {
            assert!(
                c.open().entry.contains(&r),
                "incoming EXEC required: {prefix:x?}"
            );
        }
    }
    let mut words = BODY;
    words[0] = 0xbefe0380;
    assert!(contract(&words).unwrap().open().entry.contains(&S(127)));
    let joined = [&[0xbf850001, FULL][..], &BODY].concat();
    assert!(contract(&joined).unwrap().open().entry.contains(&S(126)));
    let killed = [&[0xbf850001, NOP][..], &BODY].concat();
    assert!(!contract(&killed).unwrap().open().entry.contains(&S(126)));
}

#[test]
fn a_masked_write_does_not_define_other_lanes() {
    let mut words = BODY;
    words[12] = 0x06020100;
    let c = contract(&words).unwrap();
    assert!(c.open().entry.contains(&V(6)));
    let words = [&[0xbf850001, 0xbe900380][..], &BODY].concat();
    assert!(contract(&words).unwrap().open().entry.contains(&S(16)));
    let words = [&[0xbe900380][..], &BODY].concat();
    assert!(!contract(&words).unwrap().open().entry.contains(&S(16)));
}

#[test]
fn stage_and_controls_are_not_draw_defaults() {
    assert_eq!(
        Controls::from_tables(1, WaveSize::Wave64, &sh(), &ctx()).unwrap_err(),
        "FAST stage"
    );
    assert_eq!(
        Controls::from_tables(2, WaveSize::Wave32, &sh(), &ctx()).unwrap_err(),
        "FAST wave size"
    );
    for (reg, value, reason) in [
        (0x48, 0, "FAST vertex program"),
        (0xc8, 1, "FAST ES low"),
        (0xc9, 1, "FAST ES high"),
        (0x8a, R1 ^ (1 << 12), "FAST FLOAT_MODE"),
        (0x8a, R1 ^ (1 << 21), "FAST DX10_CLAMP"),
        (0x8a, R1 | (1 << 23), "FAST IEEE"),
        (0x8a, R1 | (1 << 20), "FAST PRIV"),
        (0x8a, R1 | (1 << 22), "FAST DEBUG_MODE"),
        (0x8a, R1 | (1 << 28), "FAST RSRC1 bit 28"),
        (0x8b, R2 | 1, "FAST SCRATCH_EN"),
        (0x8b, R2 | 64, "FAST TRAP_PRESENT"),
        (0x8b, R2 | 128, "FAST EXCP_EN"),
        (0x8b, R2 | (1 << 18), "FAST OC_LDS_EN"),
        (0x8b, R2 | (1 << 28), "FAST SHARED_VGPR_CNT"),
        (0x8b, 18, "FAST LDS_SIZE"),
        (0x8b, R2 | (1 << 27), "FAST user count"),
        (0x8b, (1 << 19) | (1 << 27) | 2, "FAST user count"),
    ] {
        let mut s = sh();
        s.insert(reg, value);
        assert_eq!(controls(&s, &ctx()).unwrap_err(), reason);
    }
    for (reg, value, reason) in [
        (0x2d3, 1, "FAST amplification"),
        (0x2d3, 640, "FAST subgroup controls"),
        (0x1c2, 0, "FAST index format"),
        (0x2e4, 1, "FAST GS instances"),
    ] {
        let mut t = ctx();
        t.insert(reg, value);
        assert_eq!(controls(&sh(), &t).unwrap_err(), reason);
    }
    for reg in sh().keys() {
        let mut s = sh();
        s.remove(reg);
        assert!(controls(&s, &ctx()).is_err());
    }
    for reg in ctx().keys() {
        let mut t = ctx();
        t.remove(reg);
        assert!(controls(&sh(), &t).is_err());
    }
}

#[test]
fn graph_exits_and_barrier() {
    for words in [
        &[0xbf820001, END][..],
        &[0xbf920000, END],
        &[NOP],
        &[0xbe802000, END],
    ] {
        assert!(Graph::decode(Isa::Ps5, words).is_err());
    }
    let words = [0xbf82ffff, END];
    let decoded = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(
        OrdinaryGraph::compare(&words, &decoded).unwrap_err(),
        "FAST graph backward edge"
    );
    for (at, replacement, reason) in [
        (4, NOP, "FAST missing barrier"),
        (4, BARRIER | 1, "FAST barrier controls"),
        (13, END | 1, "FAST END controls"),
        (0, BARRIER, "FAST multiple barriers"),
        (1, 0xbf850003, "FAST bypassed barrier"),
        (1, 0xbf85000b, "FAST bypassed barrier"),
        (8, NOP, "FAST missing allocation"),
        (0, ALLOC, "FAST multiple allocations"),
        (8, 0xbf900008, "FAST message"),
        (9, PRIM | 2, "FAST PRIM"),
        (11, POS ^ 1, "FAST POS0"),
        (11, POS | 0x400, "FAST compressed export"),
        (11, POS | 0x1000, "FAST valid-mask export"),
        (11, POS & !15, "FAST empty export"),
    ] {
        let mut words = BODY;
        words[at] = replacement;
        assert_eq!(contract(&words).unwrap_err(), reason);
    }
}

#[test]
fn reachable_effects_and_unsupported_operands() {
    for (head, reason) in [
        (&[0xe0700010, 0x14020a14][..], "FAST store"),
        (&[0xe0c80010, 0x14020a14], "FAST atomic"),
        (&[0xf0040f00, 0x00020a14], "FAST image"),
        (&[0xdc308010, 0x0a190014], "FAST GLOBAL scalar pair"),
        (&[0xd8000804, 0x00001e14], "FAST LDS atomic"),
        (&[0xd8360000, 0x00000504], "FAST GDS"),
        (&[0xf4800000, 0x00000010], "FAST scalar memory effect"),
        (&[0xe1c40010, 0], "FAST vector memory effect"),
        (&[0xe0310010, 0x14020a14], "FAST buffer to LDS"),
        (&[0xd8380804, 0x00281e14], "FAST LDS form"),
        (&[0xbc101234], "FAST register wait"),
        (&[0x7e148702], "FAST unknown register access"),
        (&[0xbe90036c], "FAST special SGPR"),
        (&[0x7e140cf9, 0x00070601], "FAST wave1 no lowering yet:"),
    ] {
        let words = [head, &BODY].concat();
        let error = contract(&words).unwrap_err();
        assert!(error.starts_with(reason), "{error} vs {reason}");
    }
    let mut words = BODY;
    words[10] = 32;
    assert_eq!(contract(&words).unwrap_err(), "FAST VGPR allocation");
    let mut far = vec![NOP; 65536];
    far[0] = 0xbf827fff;
    far[32768] = 0xbf827fff;
    far.extend(BODY);
    assert_eq!(contract(&far).unwrap_err(), "FAST program words");
}

#[test]
fn missing_exchange_and_slot_limits() {
    for (at, reason) in [(2, "FAST missing LDS write"), (5, "FAST missing LDS read")] {
        let mut words = BODY;
        words[at..at + 2].fill(NOP);
        assert_eq!(contract(&words).unwrap_err(), reason);
    }
    let mut early = BODY;
    early[8..11].copy_from_slice(&[PRIM, 7, ALLOC]);
    assert_eq!(
        contract(&early).unwrap_err(),
        "FAST export before allocation"
    );
    let mut words = BODY[..13].to_vec();
    for n in 0..32 {
        words.extend([0xf800020f | (n << 4), 0x03020100]);
    }
    words.extend([0xf80003ff, 0x03020100]);
    words.push(END);
    assert_eq!(contract(&words).unwrap_err(), "FAST PARAM capacity");
}

#[test]
fn link_table_is_not_implicit_slot_support() {
    let mut context = ctx();
    context.insert(0x1b1, 2);
    context.insert(0x1c3, 0x44);
    context.insert(0x207, 0x40000f);
    let key = controls(&sh(), &context).unwrap();
    let mut words = BODY[..11].to_vec();
    words.extend([
        0xf80000cf, 0x03020100, 0xf80008df, 0x07060504, 0xf800020f, 0x03020100, 0xf8000213,
        0x00000504, END,
    ]);
    let c = Contract::check(graph(&words), key).unwrap();
    let targets: Vec<_> = c
        .open()
        .exports
        .iter()
        .map(|slot| (slot.target, slot.mask))
        .collect();
    assert_eq!(targets, [(20, 1), (12, 15), (13, 15), (32, 15), (33, 3)]);
    assert!(c.open().required.contains(&Obligation::LinkedOutputs));
    for (at, op, reason) in [
        (13, 0xf80008d7, "FAST POS1"),
        (15, 0xf800021f, "FAST PARAM sequence"),
        (17, 0xf8000a13, "FAST PARAM controls"),
        (17, 0xf8000103, "FAST export target"),
    ] {
        let mut bad = words.clone();
        bad[at] = op;
        assert_eq!(Contract::check(graph(&bad), key).unwrap_err(), reason);
    }
    for (reg, reason) in [
        (0x1b1, "FAST output config"),
        (0x1c3, "FAST position format"),
        (0x207, "FAST output control"),
    ] {
        let mut t = context.clone();
        t.insert(reg, 0);
        assert_eq!(
            Contract::check(graph(&words), controls(&sh(), &t).unwrap()).unwrap_err(),
            reason
        );
    }
}
