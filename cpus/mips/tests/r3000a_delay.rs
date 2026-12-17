//! Every delayed GPR write of the R3000A against the twin lifting
//! (`lift_twin`): LW, LB, LBU, LH, LHU, LWL and LWR, MFC0, MFC2 and CFC2.
//! A load lands one instruction late; the instruction after it reads the old
//! value; a write to the same register in that slot wins (a load there
//! cancels the first); a load in a branch delay slot reaches the target's
//! first instruction still pending (a constant, a not-taken fall through or
//! a computed target); an exception raised by the instruction after a load
//! finds the load landed. Each program runs on the IR interpreter through
//! the twin blocks and its registers are checked against what the MIPS I
//! rules give (psx-spx "CPU Specifications", "GTE Load Delay Slots").
//! LWC2 writes a GTE register and no GPR, so it has no GPR delay: its
//! value is there for the next instruction.

use relift_cpu_mips::r3000a::lift::{self, EXC_GUARD, Exc, Twins};
use relift_cpu_mips::r3000a::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const BASE: u32 = 0x8000_1000;
const DATA: u32 = 0x8001_0000;

fn r_type(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct
}

fn i_type(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    (op << 26) | (rs << 21) | (rt << 16) | u32::from(imm)
}

fn addu(rd: u32, rs: u32, rt: u32) -> u32 {
    r_type(rs, rt, rd, 0, 0x21)
}

fn lw(rt: u32, off: u16) -> u32 {
    i_type(0x23, 1, rt, off)
}

fn li(rt: u32, v: u16) -> u32 {
    i_type(0x09, 0, rt, v)
}

fn beq(rs: u32, rt: u32, words: i16) -> u32 {
    i_type(0x04, rs, rt, words as u16)
}

fn bne(rs: u32, rt: u32, words: i16) -> u32 {
    i_type(0x05, rs, rt, words as u16)
}

fn jr(rs: u32) -> u32 {
    r_type(rs, 0, 0, 0, 0x08)
}

fn jalr(rd: u32, rs: u32) -> u32 {
    r_type(rs, 0, rd, 0, 0x09)
}

fn mfc0(rt: u32, rd: u32) -> u32 {
    0x4000_0000 | (rt << 16) | (rd << 11)
}

fn mfc2(rt: u32, rd: u32) -> u32 {
    0x4800_0000 | (rt << 16) | (rd << 11)
}

fn cfc2(rt: u32, rd: u32) -> u32 {
    0x4840_0000 | (rt << 16) | (rd << 11)
}

fn lwc2(rt: u32, off: u16) -> u32 {
    i_type(0x32, 1, rt, off)
}

const NOP: u32 = 0;
const SYSCALL: u32 = 0x0000_000C;

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        match name {
            "ps1_gte_wait" | "ps1_gte_issue" | "ps1_fetch" => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// What a run ended with.
struct End {
    st: State,
    trap: Option<u32>,
    pc: u32,
}

fn gpr(e: &End, n: u8) -> u32 {
    e.st.regs[regs::gpr(n).index()] as u32
}

/// Runs `prog` at `BASE` through the twin blocks until the pc leaves it or a
/// block raises an exception (the load in flight then lands, as
/// `rl_r3000a_guard` does). `twins` are the registers with twins.
fn run(prog: &[u32], twin_regs: &[u8], init: &[(u8, u32)]) -> End {
    let twins = Twins {
        regs: twin_regs.to_vec(),
        lo: BASE,
        span: 4 * prog.len() as u32,
    };
    let mut st = State::new(regs::regs().len());
    for &(n, v) in init {
        st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    st.regs[regs::gpr(1).index()] = u128::from(DATA);
    st.regs[regs::STATUS.index()] = 0x7000_0000 | 0x0000_0002;
    st.regs[regs::gte_data(9).index()] = 0x99;
    st.regs[regs::gte_ctrl(5).index()] = 0xC5;
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x20000],
    };
    let word = |m: &mut FlatMemory, a: u32, v: u32| {
        m.bytes[a as usize..a as usize + 4].copy_from_slice(&v.to_le_bytes())
    };
    word(&mut mem, DATA & 0x1FFF_FFFF, 0x1111_1111);
    word(&mut mem, (DATA & 0x1FFF_FFFF) + 4, 0x2222_2222);
    word(&mut mem, (DATA & 0x1FFF_FFFF) + 8, 0x8081_8283);
    for (i, w) in prog.iter().enumerate() {
        word(&mut mem, (BASE & 0x1FFF_FFFF) + 4 * i as u32, *w);
    }
    let end = BASE + 4 * prog.len() as u32;
    let mut pc = BASE;
    for _ in 0..100 {
        let (real, _) = twins.resolve(pc);
        if !(BASE..end).contains(&real) {
            break;
        }
        let at = |a: u32| {
            let i = ((a - BASE) / 4) as usize;
            prog.get(i).copied().unwrap_or(NOP)
        };
        let l = lift::lift_twin(&twins, pc, at(real), at(real + 4)).expect("lifts");
        l.block.verify().expect("verifies");
        let out = interp::run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
        if let Flow::Trap(code) = out.flow {
            land(&mut st);
            return End {
                st,
                trap: Some(code),
                pc,
            };
        }
        if std::env::var_os("DELAY_TRACE").is_some() {
            eprintln!(
                "pc {pc:#x} real {real:#x} -> {:#x}: r2 {:#x} r3 {:#x} lr {} lv {:#x}",
                out.next,
                st.regs[regs::gpr(2).index()],
                st.regs[regs::gpr(3).index()],
                st.regs[regs::LOAD_REG.index()],
                st.regs[regs::LOAD_VAL.index()]
            );
        }
        pc = out.next as u32;
    }
    land(&mut st);
    End { st, trap: None, pc }
}

/// The load in flight lands.
fn land(st: &mut State) {
    let r = st.regs[regs::LOAD_REG.index()] as usize;
    if r != 0 {
        st.regs[regs::gpr(r as u8).index()] = st.regs[regs::LOAD_VAL.index()];
        st.regs[regs::LOAD_REG.index()] = 0;
    }
}

const OLD: u32 = 7;

#[test]
fn the_next_instruction_reads_the_old_value() {
    for (name, ld, want) in [
        ("lw", lw(2, 0), 0x1111_1111u32),
        ("lb", i_type(0x20, 1, 2, 8), 0xFFFF_FF83),
        ("lbu", i_type(0x24, 1, 2, 8), 0x83),
        ("lh", i_type(0x21, 1, 2, 8), 0xFFFF_8283),
        ("lhu", i_type(0x25, 1, 2, 8), 0x8283),
    ] {
        let e = run(&[ld, addu(3, 2, 0), addu(4, 2, 0)], &[2], &[(2, OLD)]);
        assert_eq!(gpr(&e, 3), OLD, "{name}: the slot after the load");
        assert_eq!(gpr(&e, 4), want, "{name}: the instruction after it");
        assert_eq!(gpr(&e, 2), want, "{name}");
    }
}

#[test]
fn a_write_in_the_load_slot_wins() {
    let e = run(&[lw(2, 0), li(2, 5), addu(4, 2, 0)], &[2], &[(2, OLD)]);
    assert_eq!(gpr(&e, 2), 5);
    assert_eq!(gpr(&e, 4), 5);
}

#[test]
fn a_second_load_to_the_same_register_hides_the_first() {
    let e = run(
        &[lw(2, 0), lw(2, 4), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD)],
    );
    assert_eq!(gpr(&e, 3), OLD, "the first value never shows");
    assert_eq!(gpr(&e, 4), 0x2222_2222, "the second lands after its slot");
    assert_eq!(gpr(&e, 2), 0x2222_2222);
}

#[test]
fn loads_to_different_registers_both_land() {
    let e = run(
        &[lw(2, 0), lw(3, 4), addu(4, 2, 0), addu(5, 3, 0)],
        &[2, 3],
        &[(2, OLD), (3, 9)],
    );
    assert_eq!(
        gpr(&e, 4),
        0x1111_1111,
        "the first landed after the second load"
    );
    assert_eq!(gpr(&e, 5), 0x2222_2222, "the second landed after its slot");
    assert_eq!(gpr(&e, 3), 0x2222_2222);
}

#[test]
fn a_load_in_a_delay_slot_reaches_a_constant_target_pending() {
    let e = run(
        &[
            beq(0, 0, 2),
            lw(2, 0),
            li(9, 1),
            addu(3, 2, 0),
            addu(4, 2, 0),
        ],
        &[2],
        &[(2, OLD)],
    );
    assert_eq!(gpr(&e, 9), 0, "the skipped instruction did not run");
    assert_eq!(
        gpr(&e, 3),
        OLD,
        "the target's first instruction sees the old value"
    );
    assert_eq!(gpr(&e, 4), 0x1111_1111);
}

#[test]
fn a_load_in_a_delay_slot_reaches_the_fall_through_pending() {
    let e = run(
        &[bne(0, 0, 3), lw(2, 0), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD)],
    );
    assert_eq!(gpr(&e, 3), OLD);
    assert_eq!(gpr(&e, 4), 0x1111_1111);
}

#[test]
fn a_load_in_a_jr_delay_slot_reaches_a_computed_target_pending() {
    let target = BASE + 4 * 3;
    let e = run(
        &[jr(5), lw(2, 0), li(9, 1), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD), (5, target)],
    );
    assert_eq!(gpr(&e, 9), 0);
    assert_eq!(gpr(&e, 3), OLD);
    assert_eq!(gpr(&e, 4), 0x1111_1111);
}

#[test]
fn a_load_in_a_jalr_delay_slot_reaches_a_computed_target_pending() {
    let target = BASE + 4 * 3;
    let e = run(
        &[jalr(6, 5), lw(2, 0), li(9, 1), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD), (5, target)],
    );
    assert_eq!(gpr(&e, 6), BASE + 8, "the link");
    assert_eq!(gpr(&e, 3), OLD);
    assert_eq!(gpr(&e, 4), 0x1111_1111);
}

#[test]
fn a_load_in_a_delay_slot_to_the_branch_s_link_register_keeps_the_load() {
    let target = BASE + 4 * 3;
    let e = run(
        &[jalr(2, 5), lw(2, 0), li(9, 1), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD), (5, target)],
    );
    assert_eq!(
        gpr(&e, 3),
        BASE + 8,
        "the slot's load is still in flight: the link shows"
    );
    assert_eq!(gpr(&e, 4), 0x1111_1111, "the load wins after");
}

#[test]
fn an_exception_after_a_load_finds_the_load_landed() {
    let e = run(&[lw(2, 0), SYSCALL], &[2], &[(2, OLD)]);
    assert_eq!(e.trap, Some(EXC_GUARD + Exc::Sys.code()));
    assert_eq!(gpr(&e, 2), 0x1111_1111);
    let ov = r_type(4, 4, 3, 0, 0x20);
    let e = run(&[lw(2, 0), ov], &[2], &[(2, OLD), (4, 0x7FFF_FFFF)]);
    assert_eq!(e.trap, Some(EXC_GUARD + Exc::Ov.code()));
    assert_eq!(gpr(&e, 2), 0x1111_1111);
    assert_eq!(gpr(&e, 3), 0, "the faulting instruction wrote nothing");
}

#[test]
fn coprocessor_reads_are_delayed_too() {
    for (name, rd, op, want) in [
        ("mfc0", 12u32, mfc0(2, 12), 0x7000_0002u32),
        ("mfc2", 9, mfc2(2, 9), 0x99),
        ("cfc2", 5, cfc2(2, 5), 0xC5),
    ] {
        let _ = rd;
        let e = run(&[op, addu(3, 2, 0), addu(4, 2, 0)], &[2], &[(2, OLD)]);
        assert_eq!(gpr(&e, 3), OLD, "{name}: the slot after the read");
        assert_eq!(gpr(&e, 4), want, "{name}: the instruction after it");
        assert_eq!(gpr(&e, 2), want, "{name}");
    }
}

#[test]
fn lwc2_writes_a_gte_register_and_no_gpr_delay() {
    let e = run(
        &[lwc2(24, 0), mfc2(2, 24), addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, OLD)],
    );
    assert_eq!(e.st.regs[regs::gte_data(24).index()] as u32, 0x1111_1111);
    assert_eq!(gpr(&e, 3), OLD, "the mfc2's own delay");
    assert_eq!(gpr(&e, 4), 0x1111_1111);
    assert_eq!(e.pc, BASE + 16);
}

#[test]
fn lwl_and_lwr_see_the_load_in_flight() {
    let lwr = i_type(0x26, 1, 2, 0);
    let lwl = i_type(0x22, 1, 2, 3);
    let e = run(
        &[lwr, lwl, addu(3, 2, 0), addu(4, 2, 0)],
        &[2],
        &[(2, 0xAAAA_AAAA)],
    );
    assert_eq!(gpr(&e, 3), 0xAAAA_AAAA, "the slot after LWL");
    assert_eq!(gpr(&e, 4), 0x1111_1111);
}

#[test]
fn a_register_without_twins_is_refused() {
    let t = Twins {
        regs: vec![3],
        lo: BASE,
        span: 8,
    };
    let l = lift::lift_twin(&t, BASE, lw(2, 0), NOP);
    assert!(matches!(l, Err(lift::LiftError::NoTwins(2))));
}

#[test]
fn a_block_that_leaves_no_load_clears_the_one_it_took() {
    let e = run(&[lw(2, 0), addu(3, 2, 0)], &[2], &[(2, OLD)]);
    assert_eq!(e.st.regs[regs::LOAD_REG.index()], 0);
    assert_eq!(gpr(&e, 2), 0x1111_1111);
}

#[test]
fn a_misaligned_load_or_store_raises_an_address_error() {
    for (name, w, code) in [
        ("lw", i_type(0x23, 1, 2, 2), Exc::AdEL),
        ("lh", i_type(0x21, 1, 2, 1), Exc::AdEL),
        ("lhu", i_type(0x25, 1, 2, 3), Exc::AdEL),
        ("sw", i_type(0x2B, 1, 2, 1), Exc::AdES),
        ("sh", i_type(0x29, 1, 2, 1), Exc::AdES),
    ] {
        let e = run(&[w, NOP], &[2], &[(2, OLD)]);
        assert_eq!(e.trap, Some(EXC_GUARD + code.code()), "{name}");
    }
    for (name, w) in [
        ("lb", i_type(0x20, 1, 2, 1)),
        ("sb", i_type(0x28, 1, 2, 1)),
        ("lwl", i_type(0x22, 1, 2, 1)),
        ("lwr", i_type(0x26, 1, 2, 2)),
        ("swl", i_type(0x2A, 1, 2, 3)),
        ("lw aligned", i_type(0x23, 1, 2, 4)),
    ] {
        let e = run(&[w, NOP], &[2], &[(2, OLD)]);
        assert_eq!(e.trap, None, "{name}");
    }
}

#[test]
fn a_load_takes_the_cycles_of_a_ram_load() {
    use relift_ir::Op;
    let tick = |w: u32| -> u64 {
        let l = lift::lift(BASE, w, 0).expect("lifts");
        l.block
            .insts
            .iter()
            .map(|i| match i.op {
                Op::Tick(n) => u64::from(n),
                _ => 0,
            })
            .sum()
    };
    assert_eq!(tick(lw(2, 0)), u64::from(lift::LOAD_CYCLES));
    assert_eq!(tick(i_type(0x20, 1, 2, 0)), u64::from(lift::LOAD_CYCLES));
    assert_eq!(tick(lwc2(9, 0)), u64::from(lift::LOAD_CYCLES));
    assert_eq!(
        tick(i_type(0x2B, 1, 2, 0)),
        1,
        "a store goes to the write queue"
    );
    assert_eq!(tick(addu(3, 2, 0)), 1);
}

#[test]
fn gte_interlock_allows_arithmetic_but_stalls_cop2_accesses() {
    use relift_ir::Op;

    const NCDT: u32 = 0x4A00_0016;
    const NCLIP: u32 = 0x4A00_0006;
    let run = |now: &mut u64, ready: &mut u64, word, slot| {
        let l = lift::lift(BASE, word, slot).expect("lifts");
        l.block.verify().expect("valid IR");
        let mut waited = 0;
        for inst in &l.block.insts {
            match &inst.op {
                Op::Tick(n) => *now += u64::from(*n),
                Op::Intrinsic(c) if c.name == "ps1_gte_wait" => {
                    waited += ready.saturating_sub(*now);
                    *now = (*now).max(*ready);
                }
                Op::Intrinsic(c) if c.name == "ps1_gte_issue" => {
                    let Op::Const(n) = l.block.insts[c.args[0].index()].op else {
                        panic!("GTE command latency must be a constant");
                    };
                    *ready = *now + n.get() as u64;
                }
                Op::IoLoad { .. } | Op::IoStore { .. } => {
                    assert!(*now >= *ready, "COP2 memory access before GTE ready");
                }
                _ => {}
            }
        }
        waited
    };

    for (op, word, issue_cycles) in [
        ("command", NCLIP, 1),
        ("mfc2", mfc2(2, 24), 1),
        ("cfc2", cfc2(2, 24), 1),
        ("mtc2", 0x4882_C000, 1),
        ("ctc2", 0x48C2_C000, 1),
        ("lwc2", lwc2(24, 0), u64::from(lift::LOAD_CYCLES)),
        ("swc2", i_type(0x3A, 1, 24, 0), 1),
    ] {
        let mut now = 0;
        let mut ready = 0;
        assert_eq!(run(&mut now, &mut ready, NCDT, NOP), 0);
        assert_eq!(now, 1, "NCDT doesn't stall its own issue");
        assert_eq!(ready, 44, "NCDT takes 44 cycles");
        assert_eq!(run(&mut now, &mut ready, addu(3, 2, 0), NOP), 0);
        assert_eq!(now, 2, "independent arithmetic runs while NCDT is busy");
        assert_eq!(run(&mut now, &mut ready, word, NOP), 42, "{op}");
        assert_eq!(now, 44 + issue_cycles, "{op} finishes after its stall");
        assert_eq!(ready, if word == NCLIP { 52 } else { 44 }, "{op}");
    }

    let (mut now, mut ready) = (0, 0);
    run(&mut now, &mut ready, NCDT, NOP);
    assert_eq!(run(&mut now, &mut ready, beq(0, 0, 2), NCLIP), 42);
    assert_eq!((now, ready), (45, 52), "the branch ticks before its slot");
}

#[test]
fn branch_and_slot_each_fetch_once_per_execution() {
    #[derive(Default)]
    struct Fetches {
        lines: std::collections::BTreeSet<u32>,
        trace: Vec<(u32, u32)>,
    }
    impl Intrinsics for Fetches {
        fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
            if let ("ps1_fetch", [pc]) = (name, args) {
                let pc = *pc as u32;
                let miss = self.lines.insert(pc & !15);
                let cycles = if miss { 7 - ((pc & 15) / 4) } else { 0 };
                self.trace.push((pc, cycles));
                Ok(0)
            } else {
                Err(Error::UnknownIntrinsic(name))
            }
        }
    }

    // Put the branch at the end of one line and its delay slot in the next.
    let pc = BASE + 12;
    let block = lift::lift(pc, beq(0, 0, -1), li(2, 17))
        .expect("lifts")
        .block;
    let mut state = State::new(regs::regs().len());
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let mut fetches = Fetches::default();
    for _ in 0..2 {
        let out = interp::run(&block, &mut state, &mut mem, &mut fetches).expect("runs");
        assert_eq!(out.next, u64::from(pc));
        assert_eq!(state.regs[regs::gpr(2).index()], 17, "slot executed");
    }
    assert_eq!(
        fetches.trace,
        [(pc, 4), (pc + 4, 7), (pc, 0), (pc + 4, 0)],
        "only the executed branch and its slot fetch; the repeat hits both lines",
    );
}
