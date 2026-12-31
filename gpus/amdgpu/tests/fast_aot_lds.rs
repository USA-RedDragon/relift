//! The audit dispatches a pair of authored DS instructions around one barrier.

use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};
use std::collections::HashMap;
use std::path::PathBuf;

const WRITE: [u32; 2] = [0xd834_0000, 0x0000_0500];
const READ: [u32; 2] = [0xd8d8_0000, 0x0200_0001];
const FIRST: u32 = 0x1234_5678;
const SECOND: u32 = 0xdead_beef;
const STRIDE: usize = 32 + 4 * 66;
const KEEP: u32 = 0xbada_0000;
const MISSING: u32 = 0x1000;
const DUPLICATE: u32 = 0x2000;
const RANGE: u32 = 0x3000;
const ALIGN: u32 = 0x4000;
const LATE: u32 = 0x5000;
const EARLY: u32 = 0x6000;
const LANE: u32 = 0x7000;

struct Case {
    input: Vec<u32>,
    before: [u32; 2],
    after: [u32; 2],
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|v| v.to_le_bytes()).collect()
}

impl Case {
    fn new(writers: &[u32]) -> Self {
        let size = 48 + writers.len() * STRIDE;
        let mut input = vec![0; size];
        input[42..48].copy_from_slice(&[1, size as u32, writers.len() as u32, 7, 0xc0, 4]);
        for (w, record) in input[48..]
            .as_chunks_mut::<STRIDE>()
            .0
            .iter_mut()
            .enumerate()
        {
            let id = w as u32;
            record[..10].copy_from_slice(&[127, id, id << 24, writers[w], 0, 0, 0, 0, 127, 127]);
            record[10..17].copy_from_slice(&[8, 9, 10, 11, 12, 13, 14]);
            record[21..23].fill(u32::MAX);
            record[32] = 1;
            record[98..100].fill(u32::MAX);
            record[164..166].fill(u32::MAX);
            for (lane, value) in record[166..230].iter_mut().enumerate() {
                *value = KEEP + lane as u32;
            }
            record[230] = 1;
            record[232] = [FIRST, SECOND][w];
        }
        Self {
            input,
            before: WRITE,
            after: READ,
        }
    }

    fn wave(&mut self, index: usize) -> &mut [u32] {
        let start = 48 + index * STRIDE;
        &mut self.input[start..start + STRIDE]
    }

    fn check(&self, name: &str, faults: [u32; 2], values: [u32; 2]) {
        let waves = self.input[44];
        let code = Options::fast_lds_audit(waves, self.before, self.after).unwrap();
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
        let mut want = vec![0; 7696];
        want[..2].copy_from_slice(&faults);
        want[12] = faults[0] | faults[1];
        for (w, record) in self.input[48..].as_chunks::<STRIDE>().0.iter().enumerate() {
            if faults[w] != 0 {
                continue;
            }
            want[2 + w] = 1;
            let start = 16 + 65 * w;
            want[start] = record[21] >> 1;
            for lane in 0..64 {
                want[start + 1 + lane] = if record[21 + lane / 32] & (1 << (lane % 32)) != 0 {
                    values[w]
                } else {
                    KEEP + lane as u32
                };
            }
        }
        let memory = Memory {
            regions: vec![
                (0x10000, bytes(&self.input)),
                (0x20000, vec![0; 4]),
                (0x30000, vec![0; want.len() * 4]),
            ],
        };
        let done = run_workgroup(
            &code,
            &env,
            &Memory { regions: vec![] },
            memory,
            [waves, 1, 1],
            1,
            1_000_000,
        )
        .unwrap();
        assert!(done.notes.is_empty(), "{name}: {:?}", done.notes);
        assert!(done.stores.iter().all(|s| s.addr >= 0x30000));
        for (k, data) in done.mem.regions[2].1.as_chunks::<4>().0.iter().enumerate() {
            let got = u32::from_le_bytes(*data);
            assert_eq!(got, want[k], "{name} scratch word {k}");
        }
        if let Some(dir) = std::env::var_os("RELIFT_LDS_FIXTURES") {
            let path = PathBuf::from(dir).join(name);
            for (ext, words) in [("spv", &code[..]), ("abi", &self.input), ("want", &want)] {
                relift_cache::write_if_changed(&path.with_extension(ext), &bytes(words)).unwrap();
            }
        }
    }
}

#[test]
fn broadcast() {
    Case::new(&[1]).check("one", [0; 2], [FIRST, 0]);
    Case::new(&[1, 0]).check("two", [0; 2], [FIRST; 2]);
    Case::new(&[0, 1]).check("reverse", [0; 2], [SECOND; 2]);
    let mut case = Case::new(&[0, 1]);
    case.wave(1)[232] = u32::MAX;
    case.wave(0)[21..23].copy_from_slice(&[0x8000_0001, 0x8000_0001]);
    case.wave(0)[101] = u32::MAX;
    case.check("partial", [0; 2], [u32::MAX; 2]);
}

#[test]
fn unique_owner() {
    Case::new(&[0, 0]).check("missing", [MISSING; 2], [0; 2]);
    Case::new(&[1, 1]).check("duplicate", [DUPLICATE; 2], [0; 2]);
    let mut case = Case::new(&[1, 1]);
    case.wave(0)[21..23].fill(0);
    case.wave(1)[21..23].fill(0);
    case.check("unread", [DUPLICATE; 2], [0; 2]);
    let mut case = Case::new(&[1, 1]);
    case.wave(1)[34] = 508;
    case.wave(0)[100..164].fill(508);
    case.check("cross", [0; 2], [SECOND, FIRST]);
    case.wave(1)[163] = 4;
    case.check("hole", [0, MISSING], [SECOND, 0]);
}

#[test]
fn failed_worker() {
    let mut case = Case::new(&[1, 1]);
    case.wave(1)[230] = 0;
    case.check("failed", [0, 128], [FIRST, 0]);
    case.wave(0)[3] = 0;
    case.check("lost", [MISSING, 128], [0; 2]);
}

#[test]
fn byte_addresses() {
    let mut case = Case::new(&[1]);
    case.before[0] |= 504;
    case.after[0] |= 508;
    case.wave(0)[34] = 4;
    case.check("last", [0; 2], [FIRST, 0]);
    case.wave(0)[34] = 8;
    case.check("outside", [RANGE, 0], [0; 2]);
    case.wave(0)[34] = u32::MAX - 503;
    case.check("wrap", [RANGE, 0], [0; 2]);
    case.wave(0)[34] = 1;
    case.check("unaligned", [ALIGN, 0], [0; 2]);
    case.wave(0)[34] = 4;
    case.wave(0)[163] = 4;
    case.check("badread", [RANGE, 0], [0; 2]);
    case.after[0] = READ[0];
    case.wave(0)[100] = 2;
    case.check("misread", [ALIGN, 0], [0; 2]);
}

#[test]
fn phase_and_lane() {
    let mut case = Case::new(&[1]);
    case.before = READ;
    case.check("early", [EARLY, 0], [0; 2]);
    case.before = WRITE;
    case.after = WRITE;
    case.check("late", [LATE, 0], [0; 2]);
    case.after = READ;
    case.wave(0)[4] = 1 << 31;
    case.check("high", [LANE, 0], [0; 2]);
}

#[test]
fn controls_refuse() {
    for before in [
        [WRITE[0] | 0x10000, WRITE[1]],
        [WRITE[0] | 0x20000, WRITE[1]],
        [WRITE[0], WRITE[1] | 0x10000],
        [WRITE[0], WRITE[1] | 0x1000000],
        [READ[0], READ[1] | 0x100],
    ] {
        let error = Options::fast_lds_audit(1, before, READ).unwrap_err();
        assert!(error.to_string().contains("LDS controls"), "{error}");
    }
}
