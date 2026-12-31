use relift_gpu_amdgpu::lower::Options;
use relift_gpu_spvi::{Denorm, Env, Memory, Module, Run};
use std::collections::HashMap;
use std::sync::atomic::{AtomicUsize, Ordering};

const NULL: u32 = 0xfa00_0000;
const WAIT: u32 = 0xbf8c_0000;
const BASE: u32 = 0x1000;
const POLICY: u32 = 1 << 16;
const ALIGN: u32 = 1 << 17;
const WRAP: u32 = 1 << 18;
const DENIED: u32 = 1 << 19;
const REG: usize = 64;
const CONTROL: u32 = 0x3000_5004;
type State = [u32; REG + 108];

fn initial() -> State {
    let mut state = [0xabcd_abcd; REG + 108];
    state[34..38].copy_from_slice(&[BASE, 1, 64, 7]);
    state[REG..REG + 4].copy_from_slice(&[BASE, 1, 64, CONTROL]);
    state
}

fn bytes(words: &[u32]) -> Vec<u8> {
    words.iter().flat_map(|w| w.to_le_bytes()).collect()
}

fn run(code: &[u32], state: State, memory: &[u32], fault: u32, mut expected: State) {
    let spv = Options::fast_scalar_audit(code).unwrap();
    expected[63] = fault;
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
        regions: vec![(0x10000, bytes(&state)), (0x20000, bytes(memory))],
    };
    let module = Module::parse(&spv);
    let mut execution = Run::new(&module, &env, mem);
    execution.main();
    assert_eq!(
        execution.mem.read(0x10000 + 63 * 4, 4),
        u64::from(fault),
        "scalar first fault"
    );
    assert_eq!(
        execution.mem.regions[0].1,
        bytes(&expected),
        "scalar exact destination"
    );
    assert_eq!(execution.mem.regions[1].1, bytes(memory));
    if let Some(root) = std::env::var_os("RELIFT_FAST_SCALAR_DIR") {
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let path =
            std::path::PathBuf::from(root).join(NEXT.fetch_add(1, Ordering::Relaxed).to_string());
        std::fs::create_dir(&path).unwrap();
        for (name, data) in [
            ("module.spv", spv.as_slice()),
            ("abi", &state),
            ("memory", memory),
            ("expected", &expected),
        ] {
            relift_cache::write_if_changed(&path.join(name), &bytes(data)).unwrap();
        }
        eprintln!("scalar fixture {}", path.display());
    }
}

#[test]
fn widths_and_overlapping_inputs() {
    let memory: Vec<u32> = (101..=116).collect();
    for op in 0u32..=4 {
        let width = 1usize << op;
        for kind in [0, 8] {
            let code = [0xf400_0000 | ((kind + op) << 18), NULL, WAIT];
            let mut expected = initial();
            expected[REG..REG + width].copy_from_slice(&memory[..width]);
            run(&code, initial(), &memory, 0, expected);
        }
    }
}

#[test]
fn loaded_chain_and_copied_pair() {
    let code = [
        0xbe88_0400,
        0xf404_0204,
        NULL | 4,
        WAIT,
        0xf408_0204,
        NULL | 8,
        WAIT,
        0xf428_0204,
        0x181f_fffc,
        WAIT,
    ];
    let mut state = initial();
    state[REG + 12] = 12;
    let mut memory = [0; 16];
    memory[1..3].copy_from_slice(&[BASE + 8, 1]);
    memory[4..8].copy_from_slice(&[BASE + 32, 0x40001, 6, CONTROL]);
    memory[10..14].copy_from_slice(&[31, 41, 59, 26]);
    let mut expected = state;
    expected[REG + 8..REG + 12].copy_from_slice(&memory[10..14]);
    run(&code, state, &memory, 0, expected);
    memory[7] |= 1 << 31;
    expected[REG + 8..REG + 12].copy_from_slice(&memory[4..8]);
    run(&code, state, &memory, POLICY, expected);
}

#[test]
fn built_quad_and_offset_alias() {
    let code = [
        0xbe88_0300,
        0xbe89_0301,
        0xbe8a_0314,
        0xbe8b_0317,
        0xf424_0304,
        0x1800_0004,
        WAIT,
    ];
    let mut state = initial();
    state[REG + 12] = 52;
    state[REG + 20] = 64;
    state[REG + 23] = CONTROL;
    state[REG + 2] = 0;
    state[REG + 3] = 0;
    let mut expected = state;
    expected[REG + 8..REG + 12].copy_from_slice(&[BASE, 1, 64, CONTROL]);
    expected[REG + 12..REG + 14].copy_from_slice(&[71, 73]);
    let mut memory = [0; 16];
    memory[14..].copy_from_slice(&[71, 73]);
    run(&code, state, &memory, 0, expected);
    state[REG + 23] |= 1 << 23;
    let mut rejected = state;
    rejected[REG + 8..REG + 12].copy_from_slice(&[BASE, 1, 64, CONTROL | (1 << 23)]);
    run(&code, state, &memory, POLICY, rejected);
}

#[test]
fn last_word_and_complete_range() {
    let mut state = initial();
    state[REG + 8] = 60;
    let mut expected = state;
    expected[REG + 8] = 97;
    let memory = [97; 16];
    run(&[0xf420_0200, 8 << 25, WAIT], state, &memory, 0, expected);
    run(
        &[0xf420_0200, NULL | 64, WAIT],
        state,
        &memory,
        POLICY,
        state,
    );
    state[REG + 2] = 68;
    run(
        &[0xf420_0200, NULL | 64, WAIT],
        state,
        &memory,
        DENIED,
        state,
    );
    run(
        &[0xf410_0000, NULL | 4, WAIT],
        state,
        &memory,
        DENIED,
        state,
    );
    run(
        &[0xf430_0000, NULL | 4, WAIT],
        state,
        &memory,
        DENIED,
        state,
    );
}

#[test]
fn grant_is_mandatory() {
    for flags in [6, 5, 3, 15] {
        let mut state = initial();
        state[37] = flags;
        run(&[0xf404_0000, NULL, WAIT], state, &[37; 16], DENIED, state);
    }
}

#[test]
fn boundary_faults_and_no_follow_on() {
    let memory = [89; 16];
    let code = [
        0xf404_0000,
        NULL,
        WAIT,
        0xf404_0200,
        NULL,
        WAIT,
        0xbe84_0301,
    ];
    for (at, value, reason) in [
        (34, BASE + 1, ALIGN),
        (36, 63, ALIGN),
        (36, 60, DENIED),
        (36, 68, DENIED),
        (36, 0, DENIED),
        (REG, BASE - 4, DENIED),
        (REG, BASE + 60, DENIED),
        (REG, BASE + 2, ALIGN),
        (REG + 1, 0x10000, WRAP),
        (35, 0x10000, WRAP),
    ] {
        let mut state = initial();
        state[at] = value;
        run(&code, state, &memory, reason, state);
    }
    let mut state = initial();
    state[REG] = u32::MAX - 3;
    state[REG + 1] = 0xffff;
    run(&code, state, &memory, WRAP, state);
    run(&[0xf420_0000, NULL, WAIT], state, &memory, WRAP, state);
    state[34] = u32::MAX - 63;
    state[35] = 0xffff;
    state[REG + 2] = 4;
    let mut expected = state;
    expected[REG] = 89;
    run(&[0xf420_0000, NULL, WAIT], state, &memory, 0, expected);
    state[34] += 4;
    run(&[0xf420_0000, NULL, WAIT], state, &memory, WRAP, state);
}

#[test]
fn byte_offsets_and_descriptor_controls() {
    let mut state = initial();
    for (word, value, reason) in [
        (1, 0x4000_0001, POLICY),
        (1, 0x8000_0001, POLICY),
        (3, 0x1000_0000, POLICY),
        (3, 0x3100_0000, POLICY),
        (8, 2, ALIGN),
        (8, 64, POLICY),
    ] {
        state[REG + 8] = 0;
        state[REG + word] = value;
        run(
            &[0xf420_0000, 8 << 25, WAIT],
            state,
            &[5; 16],
            reason,
            state,
        );
        state = initial();
    }
    run(
        &[0xf404_0000, NULL | 1, WAIT],
        state,
        &[5; 16],
        ALIGN,
        state,
    );
    run(
        &[0xf404_0000, NULL | 0x1f_fffc, WAIT],
        state,
        &[5; 16],
        WRAP,
        state,
    );
}

#[test]
fn raw_offset_precedes_overlapping_write() {
    let memory: Vec<u32> = (101..=116).collect();
    for (reg, value, immediate) in [(0, BASE, 0x1f_f000), (106, 4, 0x1f_fffc), (107, 0, 0)] {
        let mut state = initial();
        state[REG + reg] = value;
        for op in 0u32..=4 {
            let width = 1usize << op;
            let code = [0xf400_0000 | op << 18, (reg as u32) << 25 | immediate, WAIT];
            let mut expected = state;
            expected[REG..REG + width].copy_from_slice(&memory[..width]);
            run(&code, state, &memory, 0, expected);
        }
    }
}

#[test]
fn refuses_unproved_forms() {
    for code in [
        vec![0xf404_0000, 108 << 25, WAIT],
        vec![0xf404_0000, 124 << 25, WAIT],
        vec![0xf404_0000, 126 << 25, WAIT],
        vec![0xf420_0001, NULL, WAIT],
        vec![0xf410_1900, NULL, WAIT],
        vec![0xf408_0040, NULL, WAIT],
        vec![0xf420_0000, 124 << 25, WAIT],
        vec![0xf404_0000, NULL],
        vec![0xf404_0000, NULL, 0xf404_0000, NULL, WAIT],
        vec![0xbf81_0000],
    ] {
        assert!(Options::fast_scalar_audit(&code).is_err(), "{code:x?}");
    }
}
