//! Known answers of the R5900's loads and stores, branches and system
//! instructions (`gen/r5900-mmi.sail` LQ and SQ, `gen/r5900-cop0.sail`,
//! the kernel's fixed address map in `St::translate`), worked from the EE
//! Core Instruction Set Manual and the EE Core User's Manual, run through
//! the lifted templates on the IR interpreter.

use relift_cpu_mips::r5900::lift;
use relift_cpu_mips::r5900::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, Outcome, State};

const PC: u32 = 0x0010_0000;

#[derive(Default)]
struct Rt {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, a.to_vec()));
        Ok(if name == "r5900_cop0_read" { 0x2E20 } else { 0 })
    }
}

struct Ee {
    st: State,
    mem: FlatMemory,
    rt: Rt,
}

impl Ee {
    fn new() -> Ee {
        let mut st = State::new(regs::regs().len());
        st.regs[regs::STATUS.index()] = 0x7003_0C11;
        Ee {
            st,
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x20_0000],
            },
            rt: Rt::default(),
        }
    }
    fn run(&mut self, word: u32, slot: u32) -> Outcome {
        let l = lift::lift(PC, word, slot).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.rt).expect("runs")
    }
    fn gpr(&self, n: u8) -> u128 {
        self.st.regs[regs::gpr(n).index()]
    }
    fn set(&mut self, n: u8, v: u128) {
        self.st.regs[regs::gpr(n).index()] = v;
    }
}

fn i(op: u32, rs: u32, rt: u32, imm: u32) -> u32 {
    (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)
}

const NOP: u32 = 0;

#[test]
fn lq_and_sq_move_128_bits_at_the_address_with_its_low_four_bits_clear() {
    let mut e = Ee::new();
    let q: u128 = 0x0011_2233_4455_6677_8899_AABB_CCDD_EEFF;
    e.set(8, q);
    e.set(9, 0x8000_1007);
    // sq $8, 0x13($9): 0x8000101A, stored at physical 0x1010
    e.run(i(0x1F, 9, 8, 0x13), NOP);
    assert_eq!(&e.mem.bytes[0x1010..0x1020], &q.to_le_bytes());
    // lq $10, -6($9): 0x80001001, loaded from 0x1000
    e.mem.bytes[0x1000..0x1010].copy_from_slice(&(!q).to_le_bytes());
    e.run(i(0x1E, 9, 10, 0xFFFA), NOP);
    assert_eq!(e.gpr(10), !q);
    // the uncached mirror 0x20001010 is the same RAM
    e.set(11, 0x2000_1010);
    e.run(i(0x1E, 11, 12, 0), NOP);
    assert_eq!(e.gpr(12), q);
}

#[test]
fn the_scratchpad_is_after_ram() {
    let mut e = Ee::new();
    e.mem.bytes = vec![0; 0x200_4000];
    e.set(8, 0x7000_0010);
    e.set(9, 0xDEAD_BEEF);
    // sw $9, 4($8)
    e.run(i(0x2B, 8, 9, 4), NOP);
    assert_eq!(
        &e.mem.bytes[0x200_0014..0x200_0018],
        &0xDEAD_BEEFu32.to_le_bytes()
    );
}

#[test]
fn ei_and_di_set_and_clear_eie_and_sync() {
    let mut e = Ee::new();
    let st = regs::STATUS.index();
    e.run(0x4200_0039, NOP); // di
    assert_eq!(e.st.regs[st] & 0x1_0000, 0);
    assert!(e.rt.calls.iter().any(|(n, _)| *n == "r5900_cp0_sync"));
    e.run(0x4200_0038, NOP); // ei
    assert_eq!(e.st.regs[st] & 0x1_0000, 0x1_0000);
    // user mode without EDI: nothing changes
    e.st.regs[st] = 0x7001_0C11;
    e.run(0x4200_0039, NOP);
    assert_eq!(e.st.regs[st], 0x7001_0C11);
}

#[test]
fn mfc0_and_mtc0_of_status_and_of_a_runtime_register() {
    let mut e = Ee::new();
    let st = regs::STATUS.index();
    // mfc0 $2, $12
    e.run(0x4002_6000, NOP);
    assert_eq!(e.gpr(2) as u64, 0x7003_0C11);
    // mtc0 $3, $12 keeps the writable bits only
    e.set(3, 0xFFFF_FFFF);
    e.run(0x4083_6000, NOP);
    assert_eq!(e.st.regs[st], 0xF0C7_9C1F);
    // mfc0 $4, $15 (PRId) is the runtime's
    e.st.regs[st] = 0x7003_0C11;
    e.run(0x4004_7800, NOP);
    assert_eq!(e.gpr(4) as u64, 0x2E20);
    assert!(
        e.rt.calls
            .iter()
            .any(|(n, a)| *n == "r5900_cop0_read" && a[0] == 15)
    );
}

#[test]
fn eret_goes_to_epc_with_exl_clear_and_no_delay_slot() {
    let mut e = Ee::new();
    let st = regs::STATUS.index();
    e.st.regs[st] = 0x7003_0C13;
    e.st.regs[regs::slot("CP0EPC").expect("EPC").index()] = 0x0010_2000;
    let out = e.run(0x4200_0018, NOP);
    assert_eq!(e.st.regs[st], 0x7003_0C11);
    assert_eq!(out.next, 0x0010_2000);
}

#[test]
fn a_branch_runs_its_delay_slot_and_beql_annuls_it() {
    let mut e = Ee::new();
    e.set(8, 5);
    e.set(9, 5);
    // beq $8, $9, +0x10 ; addiu $10, $0, 7
    let out = e.run(i(0x04, 8, 9, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 7);
    assert_eq!(out.next, 0x0010_0014);
    // beql not taken: the slot does not run
    e.set(9, 6);
    e.set(10, 0);
    let out = e.run(i(0x14, 8, 9, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 0);
    assert_eq!(out.next, 0x0010_0008);
}

#[test]
fn syscall_leaves_through_its_guard() {
    let mut e = Ee::new();
    let out = e.run(0x0000_000C, NOP);
    assert_eq!(out.flow, Flow::Trap(0x1000 + 8), "{out:?}");
}
