use super::*;
use relift_gpu_amdgpu::lower::fast_body::STORE_CAPACITY;

#[path = "storeloops.rs"]
pub(crate) mod storeloops;

const STORE: [u32; 2] = [0xe07c_2000, 0x8004_1110];
pub(crate) const DESCRIPTOR: [u32; 4] = [0x4000, 16 << 16, 64, 0x0001_4fac];

fn guarded() -> Vec<u32> {
    let mut words = vec![
        FULL,
        0xf408_0402,
        0xfa00_0020,
        LG0,
        0x7da4_0a80,
        0xbf88_0006,
        0x7e20_0206,
        0x7e22_0207,
        0x7e24_0208,
        0x7e26_0209,
    ];
    words.extend(STORE);
    words.extend(body(false));
    words
}

#[derive(Clone, Copy)]
pub(crate) struct Issues {
    pub(crate) active: [u64; 2],
    capacity: usize,
    skip: bool,
}

impl Issues {
    pub(crate) fn expected(self, waves: u32, scratch: &mut [u32], out: &mut [u32]) -> u32 {
        assert_eq!(out.len(), 902 + 11 * self.capacity);
        let mut count = 0;
        for w in 0..waves as usize {
            for lane in 0..64 {
                if self.skip || self.active[w] & (1_u64 << lane) == 0 {
                    continue;
                }
                let start = SCRATCH + 9 * (w * 64 + lane);
                let [a, b, c, d] = DESCRIPTOR;
                let record = [1, a, b, c, d, 32, 0x3001_4fac, 2 << 12, 3];
                scratch[start..start + 9].copy_from_slice(&record);
                if count < self.capacity {
                    let dst = 902 + 11 * count;
                    out[dst..dst + 9].copy_from_slice(&record);
                    out[dst + 9..dst + 11].copy_from_slice(&[w as u32, lane as u32]);
                }
                count += 1;
            }
        }
        out[901] = count as u32;
        if count > self.capacity {
            STORE_CAPACITY
        } else {
            0
        }
    }
}

#[test]
fn records_at_issue() {
    let words = guarded();
    let controls = tables(0, 1).unwrap();
    assert_eq!(
        Contract::check(graph(&words), controls).unwrap_err(),
        "FAST store"
    );
    for waves in [1, 2] {
        let peer = if waves == 2 { 1_u64 << 41 } else { 0 };
        let active = [1 | (1_u64 << 63), peer];
        let n = 1 + waves as usize;
        for (name, active, capacity) in [
            ("zero", [0, 0], 1),
            ("one", [1 << 35, 0], 1),
            ("many", active, n),
            ("over", active, n - 1),
            ("late", active, n),
            ("skip", [1, 0], 1),
        ] {
            let mut words = words.clone();
            let skip = name == "skip";
            if skip {
                words[5] = 0xbf89_0006;
            }
            let c = Contract::check_store_log(graph(&words), controls, capacity as u32)
                .expect("authored store log");
            assert!(
                c.open()
                    .required
                    .contains(&Obligation::StoreReadDisjointness)
            );
            assert!(c.open().required.contains(&Obligation::StoreOrderAndCommit));
            let m = emit(&c, waves, &USERS, false).unwrap();
            assert_eq!(m.store_capacity, Some(capacity as u32));
            let key = format!("store_{name}{waves}");
            fixture(&key, "reader", &m.reader);
            Case {
                bad_index: name == "late",
                stores: Some(Issues {
                    active,
                    capacity,
                    skip,
                }),
                ..Case::default()
            }
            .check(&key, &m);
        }
    }
}

#[test]
fn store_refusals() {
    let words = guarded();
    let unit = tables(0, 1).unwrap();
    for capacity in [0, 129] {
        assert_eq!(
            Contract::check_store_log(graph(&words), unit, capacity).unwrap_err(),
            "FAST store capacity"
        );
    }
    assert_eq!(
        Contract::check_store_log(graph(&words), controls(), 1).unwrap_err(),
        "FAST store domain"
    );
    assert_eq!(
        Contract::check_store_log(graph(&body(false)), unit, 1).unwrap_err(),
        "FAST store site count"
    );
    for (index, bit) in [
        (10, 1),
        (10, 1 << 12),
        (10, 1 << 13),
        (10, 1 << 14),
        (11, 1 << 23),
        (11, 1 << 24),
    ] {
        let mut bad = words.clone();
        bad[index] ^= bit;
        assert!(Contract::check_store_log(graph(&bad), unit, 1).is_err());
    }
    let mut twice = words.clone();
    twice.splice(12..12, STORE);
    assert_eq!(
        Contract::check_store_log(graph(&twice), unit, 2).unwrap_err(),
        "FAST store site count"
    );
    for (index, replacement, why) in [
        (4, 0x7da4_0a81, "FAST store v5 guard"),
        (6, 0x7e20_0280, "FAST store user move"),
        (7, 0x7e22_0306, "FAST store user move"),
        (8, 0x7e24_0210, "FAST store user origin"),
    ] {
        let mut bad = words.clone();
        bad[index] = replacement;
        assert_eq!(
            Contract::check_store_log(graph(&bad), unit, 1).unwrap_err(),
            why
        );
    }
    let mut pending = words;
    pending[3] = 0xbf80_0000;
    let c = Contract::check_store_log(graph(&pending), unit, 1).unwrap();
    assert!(
        emit(&c, 1, &USERS, false)
            .unwrap_err()
            .contains("scalarRead")
    );
}

#[test]
fn keyed_single_store() {
    use relift_gpu_amdgpu::lower::fast_body::{SlotKey, emit_unit_keyed};

    let words = guarded();
    let c = Contract::check_store_log(graph(&words), tables(0, 1).unwrap(), 1).unwrap();
    let key = SlotKey {
        declared: [4, 3],
        reserved: [5, 2],
    };
    for waves in [1, 2] {
        let m = emit_unit_keyed(&c, waves, &USERS, false, None, None, key).unwrap();
        let default = emit(&c, waves, &USERS, false).unwrap();
        assert_eq!(m.slot_key, key);
        assert_eq!(m.store_capacity, Some(1));
        assert!(m.compute != default.compute, "store lost its slot key");
        assert_eq!(m.reader, default.reader);
        for (suffix, bad_index) in [("ok", false), ("late", true)] {
            let name = format!("joined_{suffix}{waves}");
            fixture(&name, "reader", &m.reader);
            Case {
                bad_index,
                stores: Some(Issues {
                    active: [1 << 35, 0],
                    capacity: 1,
                    skip: false,
                }),
                ..Case::default()
            }
            .check(&name, &m);
        }
    }
}
