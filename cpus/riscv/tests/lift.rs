//! Known answers for each template class of both profiles, on the IR
//! interpreter: the instructions `tests/qemu/rv.py` leaves out (AUIPC, JAL,
//! JALR, ECALL, EBREAK, the CSR and privileged instructions) and the edge
//! cases of the others.

use relift_cpu_riscv::lift::{self, CSR_READ, CSR_WRITE, FENCE_I, rt::EXC_GUARD};
use relift_cpu_riscv::{Encoding, Profile, decode};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Op};

const P64: Profile = Profile::Rv64IM;
const P32: Profile = Profile::Rv32IM;
const PC: u64 = 0x1000;
const MEM: u64 = 0x8000;

#[derive(Default)]
struct Env {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Env {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(if name == CSR_READ { 0x1234 } else { 0 })
    }
}

/// The outcome of one instruction run from `regs` (x0 to x31, missing ones
/// zero) with 64 bytes of memory at `MEM`.
struct Run {
    regs: Vec<u128>,
    next: u64,
    flow: Flow,
    mem: Vec<u8>,
    env: Env,
    err: Option<Error>,
}

fn run(p: Profile, word: u32, set: &[(usize, u128)]) -> Run {
    let l = lift::lift(p, PC, word).expect("lifts");
    let mut st = State::new(32);
    for &(r, v) in set {
        st.regs[r] = v;
    }
    let mut mem = FlatMemory {
        base: MEM,
        bytes: (0..64).collect(),
    };
    let mut env = Env::default();
    let (next, flow, err) = match interp::run(&l.block, &mut st, &mut mem, &mut env) {
        Ok(o) => (o.next, o.flow, None),
        Err(e) => (0, l.block.exit.flow, Some(e)),
    };
    Run {
        regs: st.regs,
        next,
        flow,
        mem: mem.bytes,
        env,
        err,
    }
}

fn r_type(f7: u32, rs2: u32, rs1: u32, f3: u32, rd: u32, op: u32) -> u32 {
    f7 << 25 | rs2 << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op
}

fn i_type(imm: i32, rs1: u32, f3: u32, rd: u32, op: u32) -> u32 {
    ((imm as u32) & 0xFFF) << 20 | rs1 << 15 | f3 << 12 | rd << 7 | op
}

#[test]
fn int_class() {
    let addi = i_type(-1, 1, 0, 2, 0x13);
    assert_eq!(run(P64, addi, &[(1, 5)]).regs[2], 4);
    assert_eq!(run(P32, addi, &[(1, 0)]).regs[2], 0xFFFF_FFFF);
    let addi_x0 = i_type(7, 1, 0, 0, 0x13);
    assert_eq!(run(P64, addi_x0, &[(1, 5)]).regs[0], 0);
    let slli63 = i_type(63, 1, 1, 2, 0x13);
    assert_eq!(decode(slli63, P32), None);
    assert_eq!(run(P64, slli63, &[(1, 1)]).regs[2], 1 << 63);
    let addiw = i_type(1, 1, 0, 2, 0x1B);
    assert_eq!(
        run(P64, addiw, &[(1, 0x7FFF_FFFF)]).regs[2],
        0xFFFF_FFFF_8000_0000
    );
    let sra = r_type(0x20, 3, 1, 5, 2, 0x33);
    assert_eq!(
        run(P32, sra, &[(1, 0x8000_0000), (3, 33)]).regs[2],
        0xC000_0000
    );
    let sltu = r_type(0, 3, 1, 3, 2, 0x33);
    assert_eq!(run(P64, sltu, &[(1, 1), (3, u64::MAX.into())]).regs[2], 1);
    let lui = 0xFFFF_F0B7;
    assert_eq!(run(P64, lui, &[]).regs[1], 0xFFFF_FFFF_FFFF_F000);
    let auipc = 0x0000_1097;
    assert_eq!(run(P64, auipc, &[]).regs[1], u128::from(PC + 0x1000));
    assert_eq!(
        run(P32, 0x8000_0097, &[]).regs[1],
        u128::from(PC) + 0x8000_0000
    );
}

#[test]
fn mul_class() {
    let div = r_type(1, 3, 1, 4, 2, 0x33);
    assert_eq!(run(P64, div, &[(1, 7), (3, 0)]).regs[2], u64::MAX.into());
    let min64: u128 = 1 << 63;
    assert_eq!(
        run(P64, div, &[(1, min64), (3, u64::MAX.into())]).regs[2],
        min64
    );
    let rem = r_type(1, 3, 1, 6, 2, 0x33);
    assert_eq!(
        run(P64, rem, &[(1, min64), (3, u64::MAX.into())]).regs[2],
        0
    );
    assert_eq!(run(P32, rem, &[(1, 9), (3, 0)]).regs[2], 9);
    let mulhsu = r_type(1, 3, 1, 2, 2, 0x33);
    assert_eq!(
        run(P32, mulhsu, &[(1, 0xFFFF_FFFF), (3, 0xFFFF_FFFF)]).regs[2],
        0xFFFF_FFFF
    );
    let mulhu = r_type(1, 3, 1, 3, 2, 0x33);
    assert_eq!(run(P64, mulhu, &[(1, u64::MAX.into()), (3, 2)]).regs[2], 1);
    let divuw = r_type(1, 3, 1, 5, 2, 0x3B);
    assert_eq!(run(P64, divuw, &[(1, 0x1_0000_0008), (3, 2)]).regs[2], 4);
    assert_eq!(decode(divuw, P32), None);
}

#[test]
fn ldst_class() {
    let lb = i_type(3, 1, 0, 2, 0x03);
    let base = run(P64, lb, &[(1, u128::from(MEM) + 0x3D)]);
    assert!(base.err.is_some(), "an access outside memory faults");
    let lb = i_type(-1, 1, 0, 2, 0x03);
    let mut mem = run(P64, lb, &[(1, u128::from(MEM) + 0x3F)]);
    assert_eq!(mem.regs[2], 0x3E);
    mem = run(P32, i_type(0, 1, 2, 2, 0x03), &[(1, u128::from(MEM) + 4)]);
    assert_eq!(mem.regs[2], 0x0706_0504);
    let ld = i_type(8, 1, 3, 2, 0x03);
    assert_eq!(decode(ld, P32), None);
    assert_eq!(
        run(P64, ld, &[(1, u128::from(MEM))]).regs[2],
        0x0F0E_0D0C_0B0A_0908
    );
    let sw = 0x0020_A223;
    let s = run(P32, sw, &[(1, u128::from(MEM)), (2, 0xAABB_CCDD)]);
    assert_eq!(&s.mem[4..8], &[0xDD, 0xCC, 0xBB, 0xAA]);
    assert_eq!(s.mem[8], 8);
}

#[test]
fn branch_class() {
    let beq = 0x0020_8463;
    let t = run(P64, beq, &[(1, 3), (2, 3)]);
    assert_eq!(t.next, PC + 8);
    assert_eq!(run(P64, beq, &[(1, 3), (2, 4)]).next, PC + 4);
    let jal = 0x0100_00EF;
    let j = run(P64, jal, &[]);
    assert_eq!((j.next, j.regs[1]), (PC + 16, u128::from(PC + 4)));
    assert_eq!(j.flow, Flow::Call { ret: PC + 4 });
    let jalr = i_type(5, 2, 0, 1, 0x67);
    let r = run(P32, jalr, &[(2, 0x2000)]);
    assert_eq!((r.next, r.regs[1]), (0x2004, u128::from(PC + 4)));
    let ret = i_type(0, 1, 0, 0, 0x67);
    let r = run(P64, ret, &[(1, 0x3000)]);
    assert_eq!((r.next, r.flow), (0x3000, Flow::Return));
    let l = lift::lift(P64, PC, jalr).expect("lifts");
    assert!(
        l.block
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Guard(_, c) if c == EXC_GUARD)),
        "a target not 4-byte aligned raises the misaligned fetch exception"
    );
}

#[test]
fn system_class() {
    let ecall = lift::lift(P64, PC, 0x0000_0073).expect("lifts");
    assert_eq!(ecall.trap, Some(8));
    assert_eq!(ecall.block.exit.flow, Flow::Trap(8));
    assert_eq!(run(P64, 0x0000_0073, &[]).next, PC + 4);
    let ebreak = lift::lift(P32, PC, 0x0010_0073).expect("lifts");
    assert_eq!(ebreak.trap, Some(3));
    assert_eq!(run(P32, 0x0010_0073, &[]).next, PC);
    let fence = lift::lift(P64, PC, 0x0FF0_000F).expect("lifts");
    assert!(
        fence
            .block
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Fence(_)))
    );
    assert_eq!(decode(0x8330_000F, P64), Some(Encoding::FenceTso));
    let fi = run(P64, 0x0000_100F, &[]);
    assert_eq!(fi.env.calls, vec![(FENCE_I, vec![])]);
}

#[test]
fn csr_class() {
    let rdcycle = 0xC000_2573;
    let r = run(P64, rdcycle, &[]);
    assert_eq!(r.regs[10], 0x1234);
    assert_eq!(r.env.calls, vec![(CSR_READ, vec![0xC00])]);
    let rdcycleh = 0xC800_2573;
    assert_eq!(lift::lift(P64, PC, rdcycleh).expect("lifts").trap, Some(2));
    assert_eq!(lift::lift(P32, PC, rdcycleh).expect("lifts").trap, None);
    let csrw_cycle = 0xC000_9073;
    assert_eq!(
        lift::lift(P64, PC, csrw_cycle).expect("lifts").trap,
        Some(2)
    );
    let csrw_mstatus = 0x3000_9073;
    assert_eq!(
        lift::lift(P64, PC, csrw_mstatus).expect("lifts").trap,
        Some(2)
    );
    let csrrwi_mscratch = 0x3402_D073;
    assert_eq!(
        lift::lift(P32, PC, csrrwi_mscratch).expect("lifts").trap,
        Some(2)
    );
    assert!(
        !run(P64, rdcycle, &[])
            .env
            .calls
            .iter()
            .any(|c| c.0 == CSR_WRITE)
    );
}

#[test]
fn privileged_class() {
    for w in [
        0x3020_0073,
        0x1020_0073,
        0x1050_0073,
        0x1200_0073,
        0x1201_0073,
    ] {
        for p in [P64, P32] {
            let l = lift::lift(p, PC, w).expect("lifts");
            assert_eq!(l.trap, Some(2), "{w:#010x} is illegal in user mode");
            assert_eq!(l.enc.class(), "privileged");
        }
    }
}

#[test]
fn every_row_lifts_on_its_profiles() {
    for &(e, mask, value, ps, _) in relift_cpu_riscv::forms() {
        for p in Profile::ALL {
            if ps & p.bit() == 0 {
                continue;
            }
            let w = value | (0x5A5A_5A5A & !mask & !(31 << 7));
            if decode(w, p) == Some(e) {
                lift::lift(p, PC, w).unwrap_or_else(|err| panic!("{} on {p:?}: {err}", e.name()));
            }
        }
    }
}
