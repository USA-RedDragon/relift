//! Authored wave branches whose scalar effects depend on a single upper-half lane.
use relift_gpu_amdgpu::{
    Decode, Isa,
    lower::{Options, lower_ps5_live_v1, lower_ps5_live_v2},
};
use relift_gpu_spvi::{Denorm, Env, Memory, group::run_workgroup};

fn program(equal_lane: u32, zero_branch: bool) -> Vec<u32> {
    vec![
        0xbe82_0380,
        0x7d84_0080 + equal_lane,
        if zero_branch {
            0xbf86_0001
        } else {
            0xbf87_0001
        },
        0xbe82_0381,
        0x3400_0082 | 3 << 17,
        0x7e08_0202,
        0xdc70_8000,
        0x0000_0403,
        0xbbfd_0000,
        0xbf81_0000,
    ]
}

fn words(bytes: &[u32]) -> Vec<u8> {
    bytes.iter().flat_map(|x| x.to_le_bytes()).collect()
}

fn options() -> Options {
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o
}

fn drive(spv: &[u32], host_threads: [u32; 3]) -> Vec<u32> {
    let mut run = drive_window(spv, host_threads, [0x4000, 0, 0, 0], &[0x5715_71a5; 4096]);
    assert_eq!(run.read(0x10000 + 33 * 4, 4), 0);
    (0..64)
        .map(|i| run.read(0x20000 + 4 * i, 4) as u32)
        .collect()
}

fn drive_window(spv: &[u32], host_threads: [u32; 3], user: [u32; 4], window: &[u32]) -> Memory {
    drive_pages(spv, host_threads, user, window, [1, 0, 0])
}

fn drive_pages(
    spv: &[u32],
    host_threads: [u32; 3],
    user: [u32; 4],
    window: &[u32],
    rights: [u32; 3],
) -> Memory {
    let env = Env {
        uniforms: [((0, 0), 0x10000), ((0, 1), 0x20000)].into_iter().collect(),
        denorm: Denorm::Preserve,
        canonical_nan: false,
        mul_zero_positive: false,
        arrays: Default::default(),
        io: Default::default(),
        images: Default::default(),
        log_stores: false,
        local_id: [0; 3],
        group_id: [0; 3],
        local_index: 0,
        subgroup_size: 1,
        fold_identity: false,
    };
    let mut abi = [0; 45];
    abi[..4].copy_from_slice(&user);
    abi[36] = 0x4000;
    abi[42..].copy_from_slice(&rights);
    let regions = vec![(0x10000, words(&abi)), (0x20000, words(window))];
    run_workgroup(
        spv,
        &env,
        &Memory { regions: vec![] },
        Memory { regions },
        host_threads,
        1,
        4_000_000,
    )
    .unwrap()
    .mem
}

#[test]
fn wave_zero_claims_the_first_miss_before_wave_one() {
    let raw = [
        0xd7460000, 0x04010e04, 0x7d840080, 0xbf860003, 0xf4000400, 0xfa000000, 0xbf820002,
        0xf4000400, 0xfa000004, 0xbf8cc07f, 0x7e020210, 0xf40c0201, 0xfa000010, 0xbf8cc07f,
        0xf0200100, 0x00020100, 0xbf810000,
    ];
    let guest = Isa::Ps5.decode_all(&raw).unwrap();
    let options = Options {
        wave64: true,
        float_mode: 0xc0,
        ieee: false,
        ..Options::compute_wave(4, [128, 1, 1], 1, 0)
    };
    let spv = lower_ps5_live_v2(&guest, &options).unwrap();
    assert!(
        spv.windows(6)
            .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1])
    );
    for count in [0, 1, 2] {
        let mut window = vec![0; 8192];
        window[4..12].copy_from_slice(&[
            0x80,
            0xc160_0000,
            0x3ff,
            0x8000_0204,
            0,
            0x0070_0000,
            0,
            0,
        ]);
        window.extend(1..=count);
        let mut run = drive_pages(&spv, [64, 1, 1], [0xc000, 0, 0x4000, 0], &window, [0, 2, 0]);
        let record = [38, 39, 40, 41].map(|word| run.read(0x10000 + 4 * word, 4));
        if count < 2 {
            assert_eq!(record, [1, 0xc000 + 4 * u64::from(count), 0, 4]);
        } else {
            assert_eq!(record, [0; 4]);
            assert_eq!(run.read(0x10000 + 33 * 4, 4), 0);
            for i in 0..128 {
                assert_eq!(run.read(0x24000 + i * 4, 4), 1 + i / 64);
            }
        }
    }
}

#[test]
fn eligible_guarded_wave_lowers_to_one_host_invocation_per_lane() {
    let raw = program(63, true);
    let guest = Isa::Ps5.decode_all(&raw).unwrap();
    let spv = lower_ps5_live_v2(&guest, &options()).unwrap();
    assert!(
        spv.windows(6)
            .any(|op| { op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1] }),
        "guarded wave did not emit LocalSize 64 1 1"
    );
}

fn assert_legacy(raw: &[u32], instruction: &str) {
    let guest = Isa::Ps5.decode_all(raw).unwrap();
    assert!(guest.iter().any(|i| i.name() == instruction));
    let spv = lower_ps5_live_v2(&guest, &options()).unwrap();
    assert!(
        spv.windows(6)
            .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 1, 1, 1]),
        "projection incorrectly admitted {instruction}"
    );
}

#[test]
fn mask_derived_scc_stays_nonuniform_across_non_writers() {
    for (word, instruction) in [(0x9308_8181, "S_MUL_I32"), (0xbbfd_0000, "S_WAITCNT_VSCNT")] {
        let mut raw = program(63, true);
        raw.splice(2..3, [0x8786_7e6a, word, 0xbf85_0001]);
        assert_legacy(&raw, instruction);
    }
}

#[test]
fn swapped_vector_offset_is_not_proved_disjoint() {
    let mut raw = program(63, true);
    raw.insert(5, 0x7e0e_cb03);
    assert_legacy(&raw, "V_SWAP_B32");
}

#[test]
fn vector_compare_to_exec_cannot_mask_offset_initialization() {
    let mut raw = program(63, true);
    raw.splice(4..4, [0xd4c2_007e, 0x0202_0080]);
    raw.insert(7, 0xbefe_04c1);
    assert_legacy(&raw, "V_CMP_EQ_U32");
}

#[test]
fn half_mask_transfer_to_other_half_uses_legacy() {
    let mut raw = program(63, true);
    raw.insert(5, 0xbeeb_3c80);
    assert_legacy(&raw, "S_AND_SAVEEXEC_B32");
}

#[test]
fn projected_table_instructions_keep_one_body() {
    for (word, name) in [(0x7e146d00, "V_COS_F32"), (0x7e146700, "V_SQRT_F32")] {
        let mut raw = program(63, true);
        raw.splice(4..4, [word, word]);
        let guest = Isa::Ps5.decode_all(&raw).unwrap();
        assert_eq!(guest[4].name(), name);
        let o = Options {
            float_mode: 0xc0,
            ieee: false,
            ..options()
        };
        let spv = lower_ps5_live_v2(&guest, &o).unwrap();
        assert!(
            spv.windows(6)
                .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1])
        );
        let mut ops = &spv[5..];
        let mut calls = Vec::new();
        while let Some(&opcode) = ops.first() {
            if opcode as u16 == 57 {
                calls.push(ops[3]);
            }
            ops = &ops[(opcode >> 16) as usize..];
        }
        assert_eq!(calls.len(), 2);
        assert_eq!(calls[0], calls[1]);
    }
}

#[test]
fn empty_wave_does_not_check_invalid_image_descriptor() {
    let raw = [
        0xd7460004, 0x04010604, 0xd7460005, 0x04050605, 0x7e0c0206, 0xf40c0400, 0xfa000000,
        0xbf8cc07f, 0xf40c0201, 0xfa000020, 0xbf8cc07f, 0x7e0002f2, 0x7e0202f0, 0x7e0402f0,
        0x7e0602f2, 0x7d840100, 0xbefe086a, 0xf0000308, 0x00040800, 0xbf8c3f70, 0xf0200f10,
        0x00020004, 0xbf810000,
    ];
    let guest = Isa::Ps5.decode_all(&raw).unwrap();
    let mut options = Options::compute_wave(4, [8, 8, 1], 7, 1);
    options.wave64 = true;
    options.float_mode = 0xc0;
    options.ieee = false;
    let spv = lower_ps5_live_v2(&guest, &options).unwrap();
    assert!(
        spv.windows(6)
            .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1])
    );
    let mut run = drive_window(&spv, [64, 1, 1], [0x4000, 0, 0x4000, 0], &[0; 4096]);
    assert_eq!(
        run.read(0x10000 + 33 * 4, 4),
        0,
        "inactive image access faulted"
    );
    assert_eq!(
        run.read(0x10000 + 38 * 4, 4),
        0,
        "inactive image access missed"
    );
}

#[test]
fn partial_window_reports_the_first_missing_lane_before_retry() {
    let raw = program(63, true);
    let guest = Isa::Ps5.decode_all(&raw).unwrap();
    let projected = lower_ps5_live_v2(&guest, &options()).unwrap();
    let mut legacy = Options::compute_wave(2, [64, 1, 1], 1, 0);
    legacy.wave64 = true;
    let legacy = lower_ps5_live_v2(&guest, &legacy).unwrap();
    for (spv, threads) in [(&projected, [64, 1, 1]), (&legacy, [1, 1, 1])] {
        let x = threads[0];
        assert!(
            spv.windows(6)
                .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, x, 1, 1])
        );
    }
    let summary = |spv: &[u32], threads| {
        let mut mem = drive_window(spv, threads, [0x4000, 0, 0, 0], &[0x5715_71a5; 17]);
        [33, 38, 39, 40, 41].map(|word| mem.read(0x10000 + 4 * word, 4))
    };
    let observed = summary(&legacy, [1, 1, 1]);
    assert_ne!(observed[0], 0);
    assert_eq!(observed[1..], [1, 0x4044, 0, 4]);
    assert_eq!(summary(&projected, [64, 1, 1]), observed);
    assert_eq!(drive(&projected, [64, 1, 1]), drive(&legacy, [1, 1, 1]));
}

#[test]
fn guarded_branch_uses_the_whole_wave_and_preserves_scalar_effects() {
    for (lane, zero_branch, expected) in
        [(63, true, 1), (64, true, 0), (63, false, 0), (64, false, 1)]
    {
        let raw = program(lane, zero_branch);
        let guest = Isa::Ps5.decode_all(&raw).unwrap();
        let old = lower_ps5_live_v1(&guest, &options()).unwrap();
        let projected = lower_ps5_live_v2(&guest, &options()).unwrap();
        assert!(
            projected
                .windows(6)
                .any(|op| { op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1] }),
            "exact comparison used the fallback instead of projection"
        );
        let observed = drive(&old, [1, 1, 1]);
        assert_eq!(observed, vec![expected; 64]);
        assert_eq!(drive(&projected, [64, 1, 1]), observed);
    }
}

fn selections(raw: &[u32]) -> usize {
    let guest = Isa::Ps5.decode_all(raw).unwrap();
    let spv = lower_ps5_live_v2(&guest, &options()).unwrap();
    assert!(
        spv.windows(6)
            .any(|op| op[0] == 0x0006_0010 && op[2..] == [17, 64, 1, 1])
    );
    let mut ops = &spv[5..];
    let mut count = 0;
    while let Some(&opcode) = ops.first() {
        count += usize::from(opcode as u16 == 247);
        ops = &ops[(opcode >> 16) as usize..];
    }
    count
}

#[test]
fn adjacent_vector_moves_share_only_an_unchanged_exec() {
    let base = program(63, true);
    let mut run = base.clone();
    run.splice(5..5, [0x7e080280, 0x7e080281]);
    assert_eq!(selections(&run), selections(&base));
    let mut split = run.clone();
    split.insert(7, 0xbefe0480);
    assert!(selections(&split) > selections(&run));
    let guest = Isa::Ps5.decode_all(&split).unwrap();
    let projected = lower_ps5_live_v2(&guest, &options()).unwrap();
    assert_eq!(drive(&projected, [64, 1, 1]), vec![0x5715_71a5; 64]);
}
#[test]
fn vector_run_stops_before_a_branch_target() {
    let mut raw = program(63, true);
    raw.splice(5..6, [0x7e080281, 0xbf870001, 0x7e080280, 0x7e080304]);
    let guest = Isa::Ps5.decode_all(&raw).unwrap();
    selections(&raw);
    let projected = lower_ps5_live_v2(&guest, &options()).unwrap();
    assert_eq!(drive(&projected, [64, 1, 1]), vec![1; 64]);
}
