use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::HashMap;
use std::path::PathBuf;

const USERS: [u8; 9] = [17, 8, 2, 10, 11, 12, 13, 14, 15];
const ROWS: [(u8, u64); 2] = [(5, 1), (3, 0x8000_0001_8000_0001)];
const STRIDE: usize = 164;
const SECOND: usize = 48 + STRIDE;
const SCRATCH: usize = 7696;

fn record(waves: u32) -> Vec<u32> {
    let size = 48 + waves as usize * STRIDE;
    let mut words = vec![0xdead_beef; size];
    words[42..48].copy_from_slice(&[1, size as u32, waves, 9, 0xc0, 2]);
    for (n, w) in words[48..]
        .as_chunks_mut::<STRIDE>()
        .0
        .iter_mut()
        .enumerate()
    {
        let id = n as u32;
        w[..10].copy_from_slice(&[
            127,
            id,
            0x2040_0201 | id << 24,
            1 + id,
            0x8000_0001,
            id,
            17,
            93,
            511,
            511,
        ]);
        for (i, reg) in USERS.into_iter().enumerate() {
            w[10 + i] = u32::from(reg);
            w[21 + i] = value(id, i);
        }
        w[32] = 1;
        w[33] = 0;
        w[34] = 37 + id;
        w[98] = 0x8000_0001;
        w[99] = 0x8000_0001;
        for lane in [0, 31, 32, 63] {
            w[100 + lane] = 900 + lane as u32 + id;
        }
    }
    words
}

fn expected(waves: u32, faults: [u32; 2], len: usize, users: &[u8]) -> Vec<u32> {
    let mut out = vec![0; len];
    if len < 16 {
        return out;
    }
    out[..2].copy_from_slice(&faults);
    out[12] = faults[0] | faults[1];
    for (n, fault) in faults.into_iter().take(waves as usize).enumerate() {
        if fault != 0 {
            continue;
        }
        out[2 + n] = 1;
        let id = n as u32;
        out[14 + n] = 0x2040_0201 | id << 24;
        let dst = &mut out[16 + n * 258..];
        dst[3] = 0x2040_0201 | id << 24;
        dst[106..108].copy_from_slice(&[17, 93]);
        dst[126..130].copy_from_slice(&[1 + id, 0x8000_0001, id, id]);
        for (i, &reg) in users.iter().enumerate() {
            dst[usize::from(reg)] = value(id, i);
        }
        dst[130] = 37 + id;
        for lane in [0, 31, 32, 63] {
            dst[194 + lane] = 900 + lane as u32 + id;
        }
    }
    out
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|v| v.to_le_bytes()).collect()
}

fn check(name: &str, waves: u32, words: &[u32], faults: [u32; 2], len: usize) {
    check_users(name, waves, words, faults, len, &USERS);
}

fn value(id: u32, slot: usize) -> u32 {
    0xfeed_0001 + (id << 8) + slot as u32
}

fn check_users(name: &str, waves: u32, words: &[u32], faults: [u32; 2], len: usize, users: &[u8]) {
    let code = Options::fast_entry_audit(waves, users, &ROWS).unwrap();
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, 0), 0x10000), ((0, 1), 0x20000), ((0, 3), 0x30000)]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: true,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mem = Memory {
        regions: vec![
            (0x10000, bytes(words)),
            (0x20000, vec![0; 4]),
            (0x30000, vec![0; len * 4]),
        ],
    };
    let done = run_workgroup(
        &code,
        &env,
        &Memory { regions: vec![] },
        mem,
        [waves, 1, 1],
        1,
        1_000_000,
    )
    .unwrap();
    assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
    assert!(done.stores.iter().all(|s| s.addr >= 0x30000));
    let want = expected(waves, faults, len, users);
    for (k, data) in done.mem.regions[2].1.as_chunks::<4>().0.iter().enumerate() {
        let got = u32::from_le_bytes(*data);
        assert_eq!(got, want[k], "{name} scratch word {k}");
    }
    if let Some(dir) = std::env::var_os("RELIFT_ENTRY_FIXTURES") {
        let path = PathBuf::from(dir).join(name);
        for (ext, values) in [("spv", &code[..]), ("abi", words), ("want", &want)] {
            relift_cache::write_if_changed(&path.with_extension(ext), &bytes(values)).unwrap();
        }
    }
}

#[test]
fn wave_variants() {
    check("one", 1, &record(1), [0, 0], SCRATCH);
    check("two", 2, &record(2), [0, 0], SCRATCH);
}

#[test]
fn failed_worker_still_meets_peer() {
    for (name, word, value, fault) in [
        ("index", 1, 0, 2),
        ("merged", 2, 0, 4),
        ("exec", 0, 119, 8),
        ("scc", 5, 2, 16),
        ("vcc", 0, 63, 32),
        ("value", 8, 510, 64),
        ("placement", 10, 8, 64),
        ("map", 9, 255, 64),
        ("v5", 32, 0, 128),
        ("upper", 99, 1, 128),
        ("sticky", 0, 0, 62),
    ] {
        let mut input = record(2);
        input[SECOND + word] = value;
        check(name, 2, &input, [0, fault], SCRATCH);
    }
    let mut input = record(2);
    input[48 + 32] = 0;
    check("leader", 2, &input, [128, 0], SCRATCH);
}

#[test]
fn checked_extents() {
    let mut input = record(2);
    check("short", 2, &input[..41], [1, 1], SCRATCH);
    check("scratch", 2, &input, [512, 512], 16);
    check("tiny", 2, &input, [0, 0], 3);
    input[42] = 3;
    check("old_version", 2, &input, [1, 1], SCRATCH);
    input[42] = 1;
    input[46] = 0xf0;
    check("mode", 2, &input, [1, 1], SCRATCH);
}

#[test]
fn incomplete_keys_refuse() {
    for (waves, users, rows, reason) in [
        (3, &USERS[..], &ROWS[..], "wave count"),
        (1, &[8; 33][..], &ROWS[..], "user capacity"),
        (1, &[3; 7][..], &ROWS[..], "user placement"),
        (2, &[8; 7][..], &ROWS[..], "user placement"),
        (1, &USERS[..], &[(5, 0)][..], "vector rows"),
        (1, &USERS[..], &[(5, 1), (5, 2)][..], "vector rows"),
    ] {
        let err = Options::fast_entry_audit(waves, users, rows).unwrap_err();
        assert!(err.to_string().contains(reason), "{err}");
    }
}

const WIDE: usize = 74 + 2 * 66;

fn wide_record(waves: u32, users: &[u8]) -> Vec<u32> {
    let size = 48 + waves as usize * WIDE;
    let mut words = vec![0xdead_beef; size];
    words[42..48].copy_from_slice(&[3, size as u32, waves, users.len() as u32, 0xc0, 2]);
    let valid = u32::MAX >> (32 - users.len());
    let old = record(waves);
    for (id, (dst, src)) in words[48..]
        .as_chunks_mut::<WIDE>()
        .0
        .iter_mut()
        .zip(old[48..].as_chunks::<STRIDE>().0)
        .enumerate()
    {
        dst[..8].copy_from_slice(&src[..8]);
        dst[8..10].fill(valid);
        for (i, &reg) in users.iter().enumerate() {
            dst[10 + i] = u32::from(reg);
            dst[42 + i] = value(id as u32, i);
        }
        dst[74..].copy_from_slice(&src[32..]);
    }
    words
}

#[test]
fn wide_physical_values() {
    let placement: Vec<u8> = (74..=105).rev().collect();
    for count in [12, 17, 32] {
        let users = &placement[..count];
        for waves in [1, 2] {
            let name = format!("wide{count}w{waves}");
            let words = wide_record(waves, users);
            check_users(&name, waves, &words, [0, 0], SCRATCH, users);
        }
    }
}

#[test]
fn wide_record_refusals() {
    let users: Vec<u8> = (74..=105).rev().collect();
    let second = 48 + WIDE;
    for (name, at, replacement, faults) in [
        ("count", 45, 31, [1, 1]),
        ("version", 42, 1, [1, 1]),
        ("duplicate", second + 41, 105, [0, 64]),
        ("outside", second + 41, 106, [0, 64]),
        ("missing_value", second + 8, 0x7fff_ffff, [0, 64]),
        ("missing_index", second + 9, 0x7fff_ffff, [0, 64]),
    ] {
        let mut words = wide_record(2, &users);
        words[at] = replacement;
        check_users(name, 2, &words, faults, SCRATCH, &users);
    }
}
