use super::common::{global, int, prog, spirv_val, v, vop1, vop2};
use super::fma_mix::{run_snapshot, shader};
use relift_gpu_amdgpu::lower::{
    LOGEXP_BINDING, LOGEXP_SET, LOGEXP_WORDS, Options, lower_ps5_live_v2_with_table,
};
use relift_gpu_amdgpu::{Decode, Isa};
use relift_gpu_nv::spirv::op;

pub(super) fn payload() -> Vec<u32> {
    include_str!("../../../../runtime/guests/orbis/logexp_table.inc")
        .split_whitespace()
        .map(|w| w.strip_suffix(',').unwrap().parse().unwrap())
        .collect()
}

#[test]
fn ps5_log_exp_runtime_words() {
    let log: &[u32] = &include!("../../src/lower/log.in");
    let exp: &[u32] = &include!("../../src/lower/exp.in");
    let words = payload();
    assert_eq!((LOGEXP_SET, LOGEXP_BINDING, LOGEXP_WORDS), (1, 2, 8020));
    assert_eq!((log.len(), exp.len()), (3796, 4224));
    assert_eq!(words.split_at(log.len()), (log, exp));
}

fn ops(spv: &[u32], opcode: u16) -> impl Iterator<Item = &[u32]> {
    let mut words = &spv[5..];
    std::iter::from_fn(move || {
        while let Some(&head) = words.first() {
            let (ins, rest) = words.split_at((head >> 16) as usize);
            words = rest;
            if head as u16 == opcode {
                return Some(&ins[1..]);
            }
        }
        None
    })
}

pub(super) fn table_ids(spv: &[u32]) -> Vec<u32> {
    ops(spv, op::DECORATE)
        .filter(|d| d[1..] == [33, LOGEXP_BINDING])
        .map(|d| d[0])
        .collect()
}

fn check_pixel(spv: &[u32], reads: usize) {
    spirv_val(spv);
    let ids = table_ids(spv);
    assert_eq!(ids.len(), 1);
    let id = ids[0];
    let decorated = |args: &[u32]| ops(spv, op::DECORATE).any(|d| d == args);
    assert!(decorated(&[id, 34, LOGEXP_SET]));
    assert!(decorated(&[id, 24]));
    let entry = ops(spv, op::ENTRY_POINT).next().unwrap();
    assert_eq!(entry[0], 4);
    assert_eq!(entry[4..].iter().filter(|&&i| i == id).count(), 1);
    assert!(!ops(spv, op::VARIABLE).any(|v| v[2] == 6));
    let var = ops(spv, op::VARIABLE).find(|v| v[1] == id).unwrap();
    assert_eq!(var[2..], [12]);
    let ty = |opcode, id| ops(spv, opcode).find(|t| t[0] == id).unwrap();
    let ptr = ty(op::TYPE_POINTER, var[0]);
    assert_eq!(ptr[1], 12);
    let block = ty(op::TYPE_STRUCT, ptr[2]);
    assert_eq!(block.len(), 2);
    assert!(decorated(&[block[0], 2]));
    assert!(ops(spv, op::MEMBER_DECORATE).any(|d| d == [block[0], 0, 35, 0]));
    let array = ty(op::TYPE_ARRAY, block[1]);
    assert!(decorated(&[array[0], 6, 4]));
    assert_eq!(ty(op::TYPE_INT, array[1])[1..], [32, 0]);
    assert!(ops(spv, op::CONSTANT).any(|c| c == [array[1], array[2], LOGEXP_WORDS]));
    let chains = ops(spv, op::ACCESS_CHAIN).filter(|c| c[2] == id);
    assert_eq!(chains.count(), reads);
}

#[test]
fn ps5_pixel_log_exp_access_and_bits() {
    let table = payload();
    let log = vop1(39, 2, v(2));
    let exp = vop1(37, 2, v(2));
    let both = shader([log.clone(), exp.clone()].concat()).unwrap();
    check_pixel(&both, 19);
    assert_eq!(run_snapshot(&both, [0x40000000, 0, 0], &table), 0x40000000);
    let log = shader(log).unwrap();
    check_pixel(&log, 12);
    for (input, expected) in [
        (0x3f800001, 0x3438aa3b),
        (0x3f83ffff, 0x3d35d66f),
        (0x3fffffff, 0x3f7fffff),
        (0x3f7ffff0, 0xb5b8aa41),
    ] {
        assert_eq!(run_snapshot(&log, [input, 0, 0], &table), expected);
    }
    let exp = shader(exp).unwrap();
    check_pixel(&exp, 7);
    for (input, expected) in [
        (0x3f80002c, 0x4000001e),
        (0x3f80477b, 0x40003196),
        (0xbf800001, 0x3efffffe),
        (0x42ffffff, 0x7f7fffa7),
    ] {
        assert_eq!(run_snapshot(&exp, [input, 0, 0], &table), expected);
    }
    let plain = shader(vop1(1, 2, v(3))).unwrap();
    assert!(table_ids(&plain).is_empty());
}

#[test]
fn ps5_log_exp_outlined_compute_stays_private() {
    let code = prog(&[
        vop2(26, 3, int(2), 0),
        vop1(39, 2, v(0)),
        vop1(37, 2, v(2)),
        global(28, 0, 3, 2, 0, 0),
    ]);
    let program = Isa::Ps5.decode_all(&code).unwrap();
    let mut o = Options::compute_wave(2, [64, 1, 1], 0, 0);
    o.wave64 = true;
    o.float_mode = 0xc0;
    o.ieee = false;
    let (spv, abi) = lower_ps5_live_v2_with_table(&program, &o).unwrap();
    spirv_val(&spv);
    assert_eq!(abi, 0);
    assert!(table_ids(&spv).is_empty());
    assert!(ops(&spv, 57).count() >= 2);
    let entry = ops(&spv, op::ENTRY_POINT).next().unwrap();
    let mut tables = 0;
    for var in ops(&spv, op::VARIABLE).filter(|v| v[2] == 6) {
        assert!(entry[4..].contains(&var[1]));
        tables += 1;
    }
    assert_eq!(tables, 2);
}
