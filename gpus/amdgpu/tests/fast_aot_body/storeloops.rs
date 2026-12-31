use super::*;
use relift_gpu_amdgpu::lower::fast_body::{LOOP_LIMIT, loop_stop};
use relift_gpu_spvi::group::Done;

const USERS11: [u8; 11] = [0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11];
const NOP: u32 = 0xbf80_0000;

/// Keep the loop table at byte 32 and put the store descriptor after it.
fn combined(extra: &[u32]) -> Vec<u32> {
    let mut prefix = guarded();
    prefix.truncate(12);
    prefix[2] = 0xfa00_0038;
    prefix.extend(body(false).into_iter().take(3));
    let mut words = loops::counted(extra);
    words.splice(..10, prefix);
    words
}

fn check(words: &[u32], capacity: u32) -> Result<Contract<'_>, String> {
    let ordinary = Graph::decode(Isa::Ps5, words).unwrap();
    Contract::check_unit_store_log(words, &ordinary, with_count(0, 1, 11).unwrap(), capacity)
}

/// The trace inserts a store after each guest-window load. For each worker
/// require the full private issue before even the first loop descriptor read.
/// No second issue can hide behind the same final bytes.
pub(crate) fn check_trace(done: &Done, waves: u32, want: &[u32]) {
    let first = BASE[3] + 4 * SCRATCH as u64;
    let last = BASE[3] + 4 * want.len() as u64;
    for w in 0..waves {
        let mut entered = false;
        let mut writes = vec![Vec::new(); 64];
        for s in done.stores.iter().filter(|s| s.invocation == w) {
            if (BASE[1] + 32..BASE[1] + 56).contains(&s.addr) {
                entered = true;
            }
            if (first..last).contains(&s.addr) {
                assert!(!entered);
                assert_eq!(s.bytes, 4);
                let index = ((s.addr - first) / 4) as usize;
                assert_eq!(index / (64 * 9), w as usize);
                writes[index / 9 % 64].push(index % 9);
            }
        }
        assert_eq!(entered, w == 0);
        for (lane, offsets) in writes.iter().enumerate() {
            if want[SCRATCH + 9 * (64 * w as usize + lane)] == 1 {
                assert_eq!(offsets, &[1, 2, 3, 4, 5, 6, 7, 8, 0]);
            } else {
                assert!(offsets.is_empty());
            }
        }
    }
}

#[test]
fn issue_before_guarded_loop() {
    let words = combined(&[]);
    let c = check(&words, 3).expect("checked pre-loop store");
    assert!(c.graph().cyclic());
    assert_eq!(c.barrier(), None);
    for obligation in [
        Obligation::StoreReadDisjointness,
        Obligation::StoreOrderAndCommit,
        Obligation::FaultFreeCommit,
    ] {
        assert!(c.open().required.contains(&obligation));
    }
    assert_eq!(loop_stop(LOOP_LIMIT), Some("FAST loop turn limit"));
    for waves in [1, 2] {
        let module = emit(&c, waves, &USERS11, false).unwrap();
        assert_eq!(module.store_capacity, Some(3));
        completion_only(&module.compute);
        fixture(&format!("storeloop{waves}"), "reader", &module.reader);
        for turns in [0, 1, 17, 64, 65] {
            Case {
                turns: Some(turns),
                stores: Some(Issues {
                    active: [1 | (1 << 63), 1 << 41],
                    capacity: 3,
                    skip: false,
                }),
                ..Case::default()
            }
            .check(&format!("storeloop{waves}_{turns}"), &module);
        }
    }
}

#[test]
fn keyed_loop_fault_cancels_store() {
    use relift_gpu_amdgpu::lower::fast_body::{SlotKey, emit_unit_keyed};

    let words = combined(&[]);
    let c = check(&words, 1).unwrap();
    let key = SlotKey {
        declared: [4, 3],
        reserved: [5, 2],
    };
    for waves in [1, 2] {
        let m = emit_unit_keyed(&c, waves, &USERS11, false, None, None, key).unwrap();
        assert_eq!(m.slot_key, key);
        assert_eq!(m.store_capacity, Some(1));
        assert_ne!(m.compute, emit(&c, waves, &USERS11, false).unwrap().compute);
        fixture(&format!("keyloop{waves}"), "reader", &m.reader);
        let mut active = [0_u64; 2];
        active[waves as usize - 1] = 1 << 35;
        for turns in [64, 65] {
            Case {
                turns: Some(turns),
                stores: Some(Issues {
                    active,
                    capacity: 1,
                    skip: false,
                }),
                ..Case::default()
            }
            .check(&format!("keyloop{waves}_{turns}"), &m);
        }
    }
}

#[test]
fn wrong_position_or_domain() {
    let words = combined(&[]);
    let ordinary = Graph::decode(Isa::Ps5, &words).unwrap();
    assert_eq!(
        Contract::check_unit_store_log(&words, &ordinary, with_users(11), 3).unwrap_err(),
        "FAST store domain"
    );
    assert_eq!(
        Contract::check_unit(&words, &ordinary, with_count(0, 1, 11).unwrap()).unwrap_err(),
        "FAST store"
    );
    for capacity in [0, 129] {
        assert_eq!(check(&words, capacity).unwrap_err(), "FAST store capacity");
    }
    let mut inside = combined(&STORE);
    inside[10..12].fill(NOP);
    assert_eq!(check(&inside, 3).unwrap_err(), "FAST store inside loop");
    let mut after = words.clone();
    after[10..12].fill(NOP);
    let end = after.len() - 1;
    assert_eq!(after[end], END);
    after.splice(end..end, STORE);
    assert_eq!(check(&after, 3).unwrap_err(), "FAST store after loop");
    let mut twice = words;
    twice.splice(12..12, STORE);
    assert_eq!(check(&twice, 3).unwrap_err(), "FAST store site count");
}

#[test]
fn prefix_and_latch_still_checked() {
    let mut words = combined(&[]);
    words[3] = NOP;
    assert_eq!(prove(check(&words, 3).unwrap().graph()), Err("scalarRead"));
    words[3] = LG0;
    words[6] = 0x7e20_0280;
    assert_eq!(check(&words, 3).unwrap_err(), "FAST store user move");
    let pending = combined(&[0xf420_07cc, 0xfa00_0004]);
    assert_eq!(
        prove(check(&pending, 3).unwrap().graph()),
        Err("scalarOverwrite")
    );
    let mut missed = combined(&[]);
    let at = missed.iter().position(|&w| w == 0xf408_0605).unwrap();
    missed[at + 5] = NOP;
    assert_eq!(check(&missed, 3).unwrap_err(), "FAST graph backward edge");
}
