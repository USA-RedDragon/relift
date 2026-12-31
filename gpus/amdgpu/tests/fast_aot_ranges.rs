use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;
use std::sync::atomic::{AtomicUsize, Ordering};

const BASE: u32 = 0x1000;
const NEXT_BASE: u32 = 0x8000;
const POLICY: u32 = 1 << 16;
const ALIGN: u32 = 1 << 17;
const WRAP: u32 = 1 << 18;
const DENIED: u32 = 1 << 19;
const DATA: [u32; 4] = [101, 102, 201, 202];

fn initial(address: u32, bytes: u32) -> [u32; 68] {
    let mut state = [0; 68];
    state[..3].fill(0xabcd_abcd);
    state[4..8].copy_from_slice(&[address, 1, bytes, 0x3000_0000]);
    state[11] = 0x3000_0000;
    state[12..14].fill(0xabcd_abcd);
    state[34..37].copy_from_slice(&[2, 4, 48]);
    state[42..44].copy_from_slice(&[2, 68]);
    state[48..53].copy_from_slice(&[BASE, 1, 8, 7, 0]);
    state[53..58].copy_from_slice(&[NEXT_BASE, 1, 8, 7, 8]);
    state
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn run(state: &[u32], memory: &[u32], fault: u32, result: &[u32]) {
    keyed(4, state, memory, fault, result);
}

fn keyed(key: u32, state: &[u32], memory: &[u32], fault: u32, result: &[u32]) {
    let spv = Options::fast_ranges_audit(key).unwrap();
    let mut expected = state.to_vec();
    expected[0] = fault;
    expected[3] = result.len() as u32;
    let first = result.len().min(2);
    expected[1..1 + first].copy_from_slice(&result[..first]);
    expected[12..12 + result.len() - first].copy_from_slice(&result[first..]);
    let env = Env {
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        uniforms: HashMap::from([((0, 0), 0x10000), ((0, 1), 0x20000)]),
        arrays: HashMap::new(),
        io: HashMap::new(),
        images: HashMap::new(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mem = Memory {
        regions: vec![(0x10000, bytes(state)), (0x20000, bytes(memory))],
    };
    let module = Module::parse(&spv);
    let mut execution = Run::new(&module, &env, mem);
    execution.main();
    assert_eq!(
        execution.mem.read(0x10000, 4),
        u64::from(fault),
        "ranges first fault"
    );
    assert_eq!(
        execution.mem.regions[0].1,
        bytes(&expected),
        "ranges exact destination"
    );
    assert_eq!(execution.mem.regions[1].1, bytes(memory));
    if let Some(root) = std::env::var_os("RELIFT_FAST_RANGES_DIR") {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let path =
            std::path::PathBuf::from(root).join(NEXT.fetch_add(1, Ordering::Relaxed).to_string());
        std::fs::create_dir(&path).unwrap();
        for (name, data) in [
            ("module.spv", spv.as_slice()),
            ("abi", state),
            ("memory", memory),
            ("expected", &expected),
        ] {
            relift_cache::write_if_changed(&path.join(name), &bytes(data)).unwrap();
        }
        eprintln!("ranges fixture {}", path.display());
    }
}

#[test]
fn two_ranges_and_borders() {
    let mut both = initial(BASE, 8);
    both[8..11].copy_from_slice(&[NEXT_BASE, 1, 8]);
    run(&both, &DATA, 0, &DATA);
    both[8] += 4;
    run(&both, &DATA, DENIED, &[]);
    run(&initial(BASE + 4, 4), &DATA, 0, &[102]);
    run(&initial(NEXT_BASE, 8), &DATA, 0, &[201, 202]);
    run(&initial(BASE + 8, 4), &DATA, DENIED, &[]);
    run(&initial(BASE - 4, 4), &DATA, DENIED, &[]);
    run(&initial(NEXT_BASE + 8, 4), &DATA, DENIED, &[]);
    let mut state = initial(BASE + 4, 8);
    state[53] = BASE + 8;
    run(&state, &DATA, DENIED, &[]);
    state[4] = BASE + 8;
    run(&state, &DATA, 0, &[201, 202]);
}

#[test]
fn carry_and_wrap() {
    let mut state = initial(0xffff_fffc, 4);
    state[5] = 0xffff;
    state[34] = 4;
    state[58..63].copy_from_slice(&[0xffff_fffc, 1, 8, 7, 16]);
    state[63..68].copy_from_slice(&[0xffff_fffc, 0xffff, 4, 7, 24]);
    let memory = [101, 102, 201, 202, 301, 302, 401];
    run(&state, &memory, 0, &[401]);
    state[4] = 0;
    state[5] = 2;
    run(&state, &memory, 0, &[302]);
    state[65] = 8;
    run(&state, &memory, WRAP, &[]);
}

#[test]
fn permission_is_global() {
    let mut state = initial(BASE, 4);
    state[56] = 6;
    run(&state, &DATA, DENIED, &[]);
    state[4] += 1;
    run(&state, &DATA, DENIED, &[]);
}

#[test]
fn malformed_table() {
    for (word, value) in [
        (34, 0),
        (34, 5),
        (35, 1),
        (36, 49),
        (37, 1),
        (42, 1),
        (43, 67),
        (52, 4),
        (53, BASE + 4),
        (53, BASE - 8),
        (53, NEXT_BASE + 1),
        (55, 0),
        (55, 7),
        (56, 15),
        (57, 4),
        (57, 12),
        (67, 1),
    ] {
        let mut state = initial(BASE, 4);
        state[word] = value;
        run(&state, &DATA, DENIED, &[]);
    }
    let mut state = initial(BASE, 4);
    run(&state, &DATA[..3], DENIED, &[]);
    state[43] = 67;
    run(&state[..67], &DATA, DENIED, &[]);
}

#[test]
fn sticky_fault_and_no_demand() {
    let mut state = initial(BASE + 1, 4);
    run(&state, &DATA, ALIGN, &[]);
    state[4] = BASE;
    state[6] = 12;
    run(&state, &DATA, POLICY, &[]);
    state[6] = 0;
    run(&state, &DATA, 0, &[]);
    state[34] = 0;
    run(&state, &DATA, DENIED, &[]);
    state[34] = 2;
    state[4..7].copy_from_slice(&[0xffff_fffc, 0xffff, 8]);
    run(&state, &DATA, WRAP, &[]);
}

#[test]
fn maximum_table() {
    let mut state = initial(BASE, 4).to_vec();
    state.truncate(48);
    state[34..36].copy_from_slice(&[64, 64]);
    state[43] = 48 + 64 * 5;
    let mut memory = Vec::new();
    for slot in 0..64 {
        state.extend([BASE + slot * 8, 1, 4, 7, slot * 4]);
        memory.push(101 + slot);
    }
    state[4] = BASE + 63 * 8 + 4;
    keyed(64, &state, &memory, DENIED, &[]);
    state[4] -= 4;
    keyed(64, &state, &memory, 0, &[164]);
    state[48 + 31 * 5 + 3] = 6;
    keyed(64, &state, &memory, DENIED, &[]);
}

#[test]
fn capacity_is_part_of_the_key() {
    assert!(Options::fast_ranges_audit(0).is_err());
    assert!(Options::fast_ranges_audit(65).is_err());
    let mut state = initial(BASE, 4);
    state[34..36].copy_from_slice(&[1, 1]);
    state[43] = 53;
    keyed(1, &state[..53], &DATA[..2], 0, &[101]);
    keyed(4, &state[..53], &DATA[..2], DENIED, &[]);
    state[34..36].copy_from_slice(&[3, 3]);
    state[43] = 63;
    state[58..63].copy_from_slice(&[NEXT_BASE + 8, 1, 4, 7, 16]);
    state[4] = NEXT_BASE + 8;
    keyed(3, &state[..63], &[101, 102, 201, 202, 303], 0, &[303]);
}
