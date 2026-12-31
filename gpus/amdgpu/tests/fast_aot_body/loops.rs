use super::*;

const DESCRIPTOR: u32 = 0xf408_0605;
const LIMIT: u32 = 0xf420_070c;
const TEST: u32 = 0xbf0a_1c1d;
const INC: u32 = 0x811d_811d;
const RESET: u32 = 0xbe9d_0380;
const READ: u32 = 0xf420_07cc;
pub(super) const USERS11: [u8; 11] = [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11];

/// A waited descriptor in s24:27 supplies the bound in s28 and a repeated
/// scalar read. Lane k retires when s29 reaches its existing byte offset.
pub(super) fn counted(extra: &[u32]) -> Vec<u32> {
    let mut words = program(false);
    let at = words.iter().position(|&w| w == 0x887c0802).unwrap();
    let mut body = vec![
        DESCRIPTOR,
        0xfa00_0020,
        LG0,
        LIMIT,
        0xfa00_0000,
        LG0,
        RESET,
        TEST,
        0xbf84_0000,
        READ,
        0xfa00_0004,
        LG0,
        0x801e_1d1f,
        0x7da2_021d,
        0x7e0c_021e,
        INC,
    ];
    body.extend_from_slice(extra);
    body.push(0xbf82_0000 | (7_i16 - body.len() as i16 - 1) as u16 as u32);
    let skip = body.len() as u32 - 9;
    body[8] |= skip;
    for branch in &mut words[10..12] {
        *branch += body.len() as u32;
    }
    words.splice(at..at, body);
    words
}

#[test]
fn refuse_missed_wait_and_unproved_rank() {
    let pending = counted(&[READ, 0xfa00_0004]);
    assert_eq!(prove(&graph(&pending)), Err("scalarOverwrite"));
    let waited = counted(&[READ, 0xfa00_0004, LG0]);
    prove(&graph(&waited)).unwrap();
    for (from, to) in [
        (INC, INC ^ 0x300),
        (TEST, TEST ^ 0x10000),
        (DESCRIPTOR, DESCRIPTOR + 1),
        (RESET, 0xbe9d_0300),
    ] {
        let mut words = counted(&[]);
        *words.iter_mut().find(|w| **w == from).unwrap() = to;
        let g = Graph::decode(Isa::Ps5, &words).unwrap();
        assert!(OrdinaryGraph::compare(&words, &g).is_err());
    }
    for extra in [&[ALLOC][..], &[BARRIER], &[PRIM, 7]] {
        let words = counted(extra);
        let g = Graph::decode(Isa::Ps5, &words).unwrap();
        assert!(OrdinaryGraph::compare(&words, &g).is_err());
    }
}

#[test]
fn second_turn_exposes_another_lane() {
    let mut words = counted(&[FULL]);
    let test = words.iter().position(|&w| w == TEST).unwrap();
    let latch = words.iter().position(|&w: &u32| w >> 16 == 0xbf82).unwrap();
    words[latch] -= 1;
    for branch in &mut words[10..12] {
        *branch += 2;
    }
    words.splice(test..test, [ONE, 0x7e24_0313]);
    let uses = analyze(&graph(&words), 11).unwrap();
    assert!(
        uses.iter().any(|site| {
            site.register == Vector(19) && site.verdict == Verdict::Entry(u64::MAX)
        })
    );
}

#[test]
fn loaded_limit() {
    let words = counted(&[]);
    let g = Graph::decode(Isa::Ps5, &words).unwrap();
    let (plan, _) = relift_gpu_amdgpu::cfg::progress::loaded::snapshot_roots(&g, &[8, 10]).unwrap();
    assert_eq!(plan.loops().len(), 1);
    let checked = OrdinaryGraph::compare(&words, &g).expect("checked frozen FAST loop");
    let guards: Vec<_> = checked.loop_guards().collect();
    let [guard] = guards.as_slice() else {
        panic!("expected one loaded guard");
    };
    assert_eq!(
        (guard.root, guard.bound, guard.start, guard.turns),
        (10, 28, 0, 64)
    );
    assert_eq!(g.nodes[guard.header].inst.raw[0], TEST);
    assert_eq!(g.nodes[guard.exit].inst.name(), "S_CBRANCH_SCC0");
    assert_eq!(
        g.nodes[guard.latch].flow,
        relift_gpu_amdgpu::cfg::Flow::Jump(guard.header)
    );
    let c = Contract::check(checked, with_users(11)).unwrap();
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS11, false).unwrap();
        if waves == 2 {
            Case {
                turns: Some(1),
                split_root: true,
                ..Case::default()
            }
            .check("split_root", &module);
        }
        fixture("reader", "spv", &module.reader);
        for turns in [0, 1, 17, 64, 65, u32::MAX] {
            Case {
                turns: Some(turns),
                ..Case::default()
            }
            .check(&format!("turns{waves}_{turns}"), &module);
        }
    }
}

const PUT: u32 = 0xd761_0012;
const GET: u32 = 0xd760_0012;

fn slot(lane: u32, source: u32) -> u32 {
    ((128 + lane) << 9) | source
}

/// Slot 63 is inactive even on the first turn. Slot 31 aliases it if an
/// implementation accidentally uses Wave32 addressing. Export the restored
/// bits, never the original scalar, for exact position and pixel checks.
#[test]
fn physical_slots_in_loop() {
    for lane in [0, 32, 63] {
        let mut words = counted(&[
            PUT + 1,
            slot(3, 126),
            PUT + 1,
            slot(4, 127),
            0xbefe_0480,
            PUT,
            slot(lane, 30),
            PUT,
            slot(lane ^ 32, 29),
            GET,
            slot(lane, 256 + 18),
            GET - 2,
            slot(3, 256 + 19),
            GET - 1,
            slot(4, 256 + 19),
            0xbefe_0410,
            0x7e0c_0212,
        ]);
        *words.iter_mut().find(|w| **w == 0x7e0c_021e).unwrap() = 0xbf80_0000;
        let c = Contract::check(graph(&words), with_users(11)).unwrap();
        let req = requirements(&c).expect("physical lane readiness");
        assert!(!req.rows.iter().any(|&(reg, _)| matches!(reg, 18 | 19)));
        prove(c.graph()).unwrap();
        for waves in [1, 2] {
            let module = emit(&c, waves, &USERS11, false).unwrap();
            for turns in [1, 17] {
                Case {
                    turns: Some(turns),
                    ..Case::default()
                }
                .check(&format!("slot{lane}_{waves}_{turns}"), &module);
            }
        }
    }
}

#[test]
fn physical_lane_coverage() {
    let empty = 0xbefe_0480;
    let read = |lane: u32| slot(lane, 256 + 18);
    let words = [
        empty,
        PUT,
        slot(63, 128),
        GET,
        read(63),
        GET,
        read(31),
        FULL,
        0x7e0c_0312,
        END,
    ];
    let rows = analyze(&graph(&words), 11).unwrap();
    let needs: Vec<_> = rows
        .iter()
        .filter(|site| site.register == Vector(18))
        .map(|site| site.verdict)
        .collect();
    assert_eq!(
        needs,
        [
            Verdict::Proven,
            Verdict::Entry(1 << 31),
            Verdict::Entry(u64::MAX >> 1),
        ]
    );
    let bypass = [0xbf84_0002, PUT, slot(63, 128), GET, read(63), END];
    assert!(
        analyze(&graph(&bypass), 11)
            .unwrap()
            .iter()
            .any(|site| site.register == Vector(18) && site.verdict == Verdict::Entry(1 << 63))
    );
}

#[test]
fn physical_lane_retirement() {
    let exporting = [FULL, POS, 0x1212_1212, PUT, slot(63, 128), END];
    assert_eq!(prove(&graph(&exporting)), Err("exportVector"));
    let data = 0x8001_1201;
    for (op, src, reason) in [(PUT, 128, "vmOverwrite"), (GET, 274, "vmRead")] {
        let access = slot(63, src);
        let pending = counted(&[TYPED, data, op, access, VM0]);
        assert_eq!(prove(&graph(&pending)), Err(reason));
        let waited = counted(&[TYPED, data, VM0, op, access]);
        prove(&graph(&waited)).unwrap();
    }
    let pending = counted(&[READ, 0xfa00_0004, PUT, slot(63, 31), LG0]);
    assert_eq!(prove(&graph(&pending)), Err("scalarRead"));
    let late = counted(&[PUT, slot(63, 128), TYPED, data]);
    assert_eq!(prove(&graph(&late)), Err("vmOverwrite"));
}

#[test]
fn physical_lane_refusals() {
    for (op, src) in [(PUT, 30), (GET, 274)] {
        let dynamic = counted(&[op, (29 << 9) | src]);
        let err = Contract::check(graph(&dynamic), with_users(11)).unwrap_err();
        assert_eq!(err, "FAST dynamic lane selector");
    }
    for (op, src) in [
        (PUT | 0x8000, slot(63, 128)),
        (PUT, slot(63, 128) | 1 << 18),
        (PUT, slot(64, 128)),
    ] {
        let words = [op, src, END];
        assert_eq!(prove(&graph(&words)), Err("unknownEffect"));
        assert!(analyze(&graph(&words), 11).is_err());
    }
    let narrow = 0x7e24_1501;
    let writes = |lane: u32| counted(&[narrow, PUT, slot(lane, 30), GET, slot(1, 274)]);
    let bad = writes(63);
    let err = Contract::check(graph(&bad), with_users(11)).unwrap_err();
    assert!(err.contains("live high half at V_READLANE_B32"), "{err}");
    let good = writes(1);
    Contract::check(graph(&good), with_users(11)).unwrap();
}
