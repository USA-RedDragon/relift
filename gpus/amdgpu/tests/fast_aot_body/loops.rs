use super::*;

const DESCRIPTOR: u32 = 0xf408_0605;
const LIMIT: u32 = 0xf420_070c;
const TEST: u32 = 0xbf0a_1c1d;
const INC: u32 = 0x811d_811d;
const RESET: u32 = 0xbe9d_0380;
const READ: u32 = 0xf420_07cc;
const USERS11: [u8; 11] = [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11];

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
