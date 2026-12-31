use relift_gpu_amdgpu::Isa;
use relift_gpu_amdgpu::cfg::Graph;
use relift_gpu_amdgpu::lower::{fast_graph::OrdinaryGraph, fast_wait::prove};

const END: u32 = 0xbf810000;
const BOTH: u32 = 0xbf8c0000;
const VM0: u32 = 0xbf8c3f70;
const VM1: u32 = VM0 | 1;
const LG0: u32 = 0xbf8cc07f;
const LG1: u32 = LG0 | 0x100;
const EXP0: u32 = 0xbf8cff0f;
const EXP1: u32 = EXP0 | 0x10;
const BARRIER: u32 = 0xbf8a0000;
const SEND: u32 = 0xbf900009;
const LOAD: u32 = 0xe0301000;
const V2: u32 = 0x80000208;
const V3: u32 = 0x80000308;
const USE2: u32 = 0x7e140302;
const USE3: u32 = 0x7e140303;
const SET2: u32 = 0x7e040280;
const DS: u32 = 0xd8d80000;
const WRITE: u32 = 0xd8340000;
const S16: u32 = 0xf4000400;
const OFFSET: u32 = 0xfa000000;
const POS: u32 = 0xf80000c1;
const PRIM: u32 = 0xf8000941;
const EXEC: u32 = 0xbefe04c1;

fn check(body: &[u32]) -> Result<(), &'static str> {
    let mut code = body.to_vec();
    code.push(END);
    let graph = Graph::decode(Isa::Ps5, &code).unwrap();
    prove(&OrdinaryGraph::compare(&code, &graph).unwrap())
}

#[test]
fn mulsrc_retirement() {
    for (mul, controls, reg) in [(0x100008f9, 0x0686466a, 106), (0x1000d6f9, 0x8606c603, 107)] {
        let load = 0xf4000000 | (reg << 6);
        assert_eq!(check(&[load, OFFSET, LG0, mul, controls]), Ok(()));
        assert_eq!(
            check(&[load, OFFSET, LG1, mul, controls, LG0]),
            Err("scalarRead")
        );
        assert_eq!(
            check(&[load, OFFSET, 0x7d840080, LG0, mul, controls]),
            Err("scalarOverwrite")
        );
    }
}

#[test]
fn oldest_load_only() {
    assert_eq!(check(&[LOAD, V2, LOAD, V3, VM1, USE2, VM0]), Ok(()));
    assert_eq!(check(&[LOAD, V2, LOAD, V3, VM1, USE3, VM0]), Err("vmRead"));
    assert_eq!(check(&[LOAD, V2, VM1, SET2, VM0]), Err("vmOverwrite"));
    assert_eq!(check(&[LOAD, V2, LOAD, V3, VM1, SET2, VM0]), Ok(()));
}

#[test]
fn one_issue_per_tuple_and_preissue_sources() {
    let pair = 0xe0341000;
    assert_eq!(check(&[pair, V2, VM1, USE2, VM0]), Err("vmRead"));
    assert_eq!(check(&[pair, V2, LOAD, 0x80000408, VM1, USE3, VM0]), Ok(()));
    assert_eq!(check(&[pair, V2, LOAD, V3, VM0]), Err("vmOverwrite"));
    assert_eq!(check(&[LOAD, 0x80000202, VM0]), Ok(()));
    assert_eq!(check(&[LOAD, V2, LOAD, 0x80000302, VM0]), Err("vmRead"));
    assert_eq!(check(&[LOAD, V2, WRITE, 0x208, BOTH]), Err("vmRead"));
    assert_eq!(
        check(&[LOAD, V2, 0x7e1402f9, 0x00060602, VM0]),
        Err("vmRead")
    );
    assert_eq!(check(&[LOAD, V2, 0x7e140502, VM0]), Err("vmRead"));
}

#[test]
fn joins_keep_the_youngest_pending_age() {
    assert_eq!(
        check(&[LOAD, V2, 0xbf850001, VM0, USE2, VM0]),
        Err("vmRead")
    );
    assert_eq!(check(&[LOAD, V2, 0xbf850001, VM0, VM0, USE2]), Ok(()));
    assert_eq!(
        check(&[LOAD, V2, 0xbf850002, LOAD, V3, VM1, USE2, VM0]),
        Err("vmRead")
    );
    assert_eq!(
        check(&[0xbf850002, LOAD, V2, LOAD, V3, VM1, USE2, VM0]),
        Ok(())
    );
    assert_eq!(
        check(&[LOAD, V2, 0xbf850001, END, USE2, VM0]),
        Err("vmRead")
    );
    assert_eq!(check(&[LOAD, V2, 0xbf850001, END, VM0, USE2]), Ok(()));
}

#[test]
fn literal_split_waits_and_non_waits() {
    for word in [BARRIER, 0xbfa30000, LG0, EXP0, 0xbbfd0000, 0xbf8c7f70] {
        assert_eq!(check(&[LOAD, V2, word, USE2, BOTH]), Err("vmRead"));
    }
    for word in [0xbc100000, 0xbf8c0080] {
        assert_eq!(check(&[LOAD, V2, word, USE2, BOTH]), Err("waitEncoding"));
    }
    assert_eq!(
        check(&[LOAD, V2, LOAD, V3, 0xbc7d0001, USE2, 0xbc7d0000, USE3]),
        Ok(())
    );
    assert_eq!(check(&[S16, OFFSET, 0xbd7d0000, 0xbe880310]), Ok(()));
}

#[test]
fn lgkm_is_not_one_ordered_queue() {
    let v2 = 0x02000008;
    let v3 = 0x03000008;
    assert_eq!(check(&[DS, v2, DS, v3, LG1, USE2, LG0]), Ok(()));
    assert_eq!(check(&[DS, v2, DS, v3, LG1, USE3, LG0]), Err("ldsRead"));
    assert_eq!(
        check(&[DS, v2, S16, OFFSET, SEND, LG1, USE2, LG0]),
        Err("ldsRead")
    );
    assert_eq!(check(&[DS, v2, BARRIER, SET2, LG0]), Err("ldsOverwrite"));
    assert_eq!(check(&[DS, v2, VM0, LOAD, V2, BOTH]), Err("ldsOverwrite"));
    assert_eq!(check(&[DS, v2, LG0, LOAD, V2, BOTH]), Ok(()));
    assert_eq!(
        check(&[S16, OFFSET, DS, v2, LG1, 0xbe880310, LG0]),
        Err("scalarRead")
    );
    assert_eq!(
        check(&[S16, OFFSET, S16 + 64, OFFSET, LG1, 0xbe880310, LG0]),
        Err("scalarRead")
    );
    assert_eq!(check(&[S16, OFFSET, LG0, 0xbe880310]), Ok(()));
}

#[test]
fn scalar_spans_include_descriptors_and_high_words() {
    assert_eq!(
        check(&[0xf4080400, OFFSET, 0xbe920408, LG0]),
        Err("scalarOverwrite")
    );
    assert_eq!(
        check(&[S16 + 64, OFFSET, 0xbe880410, LG0]),
        Err("scalarRead")
    );
    assert_eq!(
        check(&[S16 + 64, OFFSET, LOAD, 0x80040208, BOTH]),
        Err("scalarRead")
    );
    assert_eq!(
        check(&[S16, OFFSET, 0x7e200502, LG0]),
        Err("scalarOverwrite")
    );
    assert_eq!(check(&[S16, OFFSET, 0xb5101234, LG0]), Err("scalarRead"));
    assert_eq!(
        check(&[0xf4001ac0, OFFSET, 0xbf860001, LG0, LG0]),
        Err("scalarRead")
    );
    assert_eq!(check(&[S16, OFFSET, LG0, 0x7e200502]), Ok(()));
}

#[test]
fn terminal_and_barrier_distinctions() {
    for issue in [[LOAD, V2], [DS, 0x02000008], [S16, OFFSET]] {
        assert_eq!(check(&issue), Ok(()));
        assert_eq!(check(&[issue[0], issue[1], BOTH]), Ok(()));
    }
    assert_eq!(check(&[WRITE, 0x208, BARRIER, LG0]), Err("ldsStoreBarrier"));
    assert_eq!(check(&[WRITE, 0x208, LG0, BARRIER]), Ok(()));
    assert_eq!(check(&[WRITE, 0x208]), Err("ldsStoreEnd"));
    assert_eq!(check(&[SEND, LG1, SEND]), Err("messageOverlap"));
    assert_eq!(check(&[SEND, LG0, SEND]), Ok(()));
}

#[test]
fn export_sources_and_exec_stay_live() {
    assert_eq!(check(&[LOAD, V2, POS, 2, BOTH]), Err("vmRead"));
    assert_eq!(check(&[POS, 2, SET2]), Err("exportVector"));
    assert_eq!(check(&[POS, 2, LOAD, V2, BOTH]), Err("exportVector"));
    assert_eq!(check(&[POS, 2, EXP0, SET2]), Ok(()));
    assert_eq!(check(&[POS, 0x203, SET2]), Ok(()));
    assert_eq!(check(&[POS, 2, BARRIER, EXEC]), Err("exportExec"));
    assert_eq!(check(&[POS, 2, 0x7da80f02]), Err("exportExec"));
    assert_eq!(check(&[POS, 2, 0xbe902408]), Err("exportExec"));
    assert_eq!(check(&[POS, 2, 0xbcfd0000, EXEC]), Ok(()));
    assert_eq!(check(&[POS, 2, 0xbf850001, EXP0, EXEC]), Err("exportExec"));
}

#[test]
fn outstanding_at_end_does_not_excuse_a_hazard() {
    let ready = |body: &[u32]| {
        let mut words = vec![
            EXEC, 0xbe800380, 0xbe810380, 0xbe820380, 0xbe830380, SET2, 0x7e100280,
        ];
        words.extend_from_slice(body);
        check(&words)
    };
    assert_eq!(ready(&[LOAD, V2, POS, 2]), Err("vmRead"));
    assert_eq!(ready(&[POS, 2, LOAD, V2]), Err("exportVector"));
    assert_eq!(ready(&[POS, 2, EXP0, LOAD, V2]), Ok(()));
    assert_eq!(ready(&[LOAD, V2, SET2]), Err("vmOverwrite"));
    assert_eq!(ready(&[DS, 0x02000008, POS, 2]), Err("ldsRead"));
    assert_eq!(ready(&[DS, 0x02000008, SET2]), Err("ldsOverwrite"));
    assert_eq!(ready(&[S16, OFFSET, 0xbe880310]), Err("scalarRead"));
    assert_eq!(ready(&[S16, OFFSET, S16, OFFSET]), Err("scalarOverwrite"));
    assert_eq!(ready(&[WRITE, 0x208, LOAD, V3]), Err("ldsStoreEnd"));
}

#[test]
fn export_classes_retire_independently() {
    assert_eq!(check(&[POS, 2, POS + 16, 3, EXP1, SET2]), Ok(()));
    assert_eq!(
        check(&[POS, 2, POS + 16, 2, EXP1, SET2]),
        Err("exportVector")
    );
    assert_eq!(check(&[POS, 2, POS + 16, 3, EXP1, EXEC]), Err("exportExec"));
    assert_eq!(check(&[PRIM, 2, POS, 3, EXP1, SET2]), Err("exportVector"));
    assert_eq!(check(&[PRIM, 2, POS, 3, EXP0, SET2]), Ok(()));
}

#[test]
fn refuse_unproved_effects() {
    assert_eq!(check(&[0xbf900001]), Err("unknownEffect"));
    assert_eq!(check(&[0x50140ef9, 0x06069001]), Err("unknownEffect"));
    assert_eq!(check(&[0xf4001b00, OFFSET, BOTH]), Err("scalarSpan"));
    assert_eq!(check(&[0xe0341000, 0x8000ff08, BOTH]), Err("vectorSpan"));
    assert_eq!(check(&[LOAD, V2 | 0x00800000, BOTH]), Err("bufferControls"));
    assert_eq!(check(&[0xf8000001, 2]), Err("exportType"));
    assert_eq!(check(&[POS | 0x400, 2]), Err("exportCompressed"));
    assert_eq!(
        check(&[SEND, S16, OFFSET, LG0, LOAD, V2, VM0, POS, 2]),
        Ok(())
    );
}

#[test]
fn carry_waits_for_the_preserved_bytes() {
    let carry = 0x50040ef9;
    let low = 0x06061401;
    assert_eq!(check(&[LOAD, V2, carry, low, VM0]), Err("vmRead"));
    assert_eq!(check(&[LOAD, V2, VM0, carry, low]), Ok(()));
    assert_eq!(
        check(&[LOAD, V2, carry, 0x06060401, VM0]),
        Err("vmOverwrite")
    );
}
