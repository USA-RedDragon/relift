//! The R3000A profile stub on the IR interpreter: its MIPS I decode table,
//! the 32-bit register file and the `int` class templates.

use relift_cpu_mips::r3000a::decode::{self, Encoding};
use relift_cpu_mips::r3000a::lift::{self, EXC_GUARD, Exc};
use relift_cpu_mips::r3000a::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Width};

const PC: u32 = 0x8001_0000;

fn r_type(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct
}

fn i_type(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    (op << 26) | (rs << 21) | (rt << 16) | u32::from(imm)
}

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        match name {
            "ps1_gte_wait" | "ps1_gte_issue" | "ps1_fetch" => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// Runs `word` from the general registers `init`; gives the registers
/// after it, or the guard code it left with.
fn run(word: u32, init: &[(u8, u32)]) -> Result<State, u32> {
    let l = lift::lift(PC, word, 0).expect("lifts");
    l.block.verify().expect("verifies");
    let mut st = State::new(regs::regs().len());
    for &(n, v) in init {
        st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let out = interp::run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
    match out.flow {
        Flow::Trap(code) => Err(code),
        _ => {
            assert_eq!(out.next, u64::from(PC) + 4);
            Ok(st)
        }
    }
}

fn gpr(st: &State, n: u8) -> u128 {
    st.regs[regs::gpr(n).index()]
}

#[test]
fn register_file_is_32_bit() {
    let f = regs::regs();
    assert_eq!(f.len(), 110);
    for i in 0..32 {
        assert_eq!(f.width(regs::gpr(i)), Width::W32);
    }
    assert_eq!(f.width(regs::HI), Width::W32);
    assert_eq!(f.width(regs::LO), Width::W32);
}

#[test]
fn decodes_mips_i_only() {
    for (w, e) in [
        (0x2442_0001, Encoding::Addiu),
        (0x0000_0000, Encoding::Sll),
        (0x8c82_0000, Encoding::Lw),
        (0x8882_0000, Encoding::Lwl),
        (0x1000_0001, Encoding::Beq),
        (0x0411_0001, Encoding::Bgezal),
        (0x0000_000c, Encoding::Syscall),
        (0x4080_6000, Encoding::Mtc0),
    ] {
        assert_eq!(decode::decode(w), Some(e), "{w:#010x}");
    }
    for (w, what) in [
        (0x6442_0001, "DADDIU"),
        (0xfc82_0000, "SD"),
        (0xdc82_0000, "LD"),
        (0xc082_0000, "LL"),
        (0xe082_0000, "SC"),
        (0x5000_0001, "BEQL"),
        (0x0000_0030, "TGE"),
        (0x4200_0018, "ERET"),
        (0x4200_0002, "TLBWI"),
        (0x0000_000f, "SYNC"),
        (0xbc82_0000, "CACHE"),
        (0x4600_0000, "COP1.S"),
        (0x7000_0002, "MUL"),
    ] {
        assert_eq!(decode::decode(w), None, "{what} is not MIPS I");
    }
}

#[test]
fn every_encoding_has_a_template() {
    for (e, _, _, _) in decode::forms() {
        assert!(lift::has_template(*e), "{}", e.name());
    }
}

#[test]
fn int_wraps_at_32_bits() {
    let addu = r_type(1, 2, 3, 0, 0x21);
    let st = run(addu, &[(1, 0x7FFF_FFFF), (2, 1)]).expect("no trap");
    assert_eq!(gpr(&st, 3), 0x8000_0000);
    let add = r_type(1, 2, 3, 0, 0x20);
    assert_eq!(
        run(add, &[(1, 0x7FFF_FFFF), (2, 1)]).err(),
        Some(EXC_GUARD + Exc::Ov.code())
    );
    let addiu = i_type(0x09, 1, 2, 0xFFFF);
    let st = run(addiu, &[(1, 0)]).expect("no trap");
    assert_eq!(gpr(&st, 2), 0xFFFF_FFFF);
    let sra = r_type(0, 1, 2, 4, 0x03);
    let st = run(sra, &[(1, 0x8000_0000)]).expect("no trap");
    assert_eq!(gpr(&st, 2), 0xF800_0000);
    let sltu = r_type(1, 2, 3, 0, 0x2B);
    let st = run(sltu, &[(1, 1), (2, 0x8000_0000)]).expect("no trap");
    assert_eq!(gpr(&st, 3), 1);
}

#[test]
fn mult_and_div_fill_32_bit_hi_lo() {
    let mult = r_type(1, 2, 0, 0, 0x18);
    let st = run(mult, &[(1, 0xFFFF_FFFF), (2, 3)]).expect("no trap");
    assert_eq!(st.regs[regs::HI.index()], 0xFFFF_FFFF);
    assert_eq!(st.regs[regs::LO.index()], 0xFFFF_FFFD);
    let div = r_type(1, 2, 0, 0, 0x1A);
    let st = run(div, &[(1, 0xFFFF_FFF9), (2, 0)]).expect("no trap");
    assert_eq!(st.regs[regs::LO.index()], 1, "negative / 0");
    assert_eq!(st.regs[regs::HI.index()], 0xFFFF_FFF9);
    let st = run(div, &[(1, 0x8000_0000), (2, 0xFFFF_FFFF)]).expect("no trap");
    assert_eq!(st.regs[regs::LO.index()], 0x8000_0000);
    assert_eq!(st.regs[regs::HI.index()], 0);
}

const MEM: u64 = 0x2_0000;

/// Runs the straight-line `words` from `PC` with the load in flight carried
/// from block to block; `mem` is the bytes at physical 0x10000.
fn run_seq(words: &[u32], init: &[(u8, u32)], mem: &[(u32, u32)]) -> State {
    let mut st = State::new(regs::regs().len());
    for &(n, v) in init {
        st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    let mut m = FlatMemory {
        base: 0,
        bytes: vec![0; MEM as usize],
    };
    for &(a, v) in mem {
        m.bytes[a as usize..a as usize + 4].copy_from_slice(&v.to_le_bytes());
    }
    let mut pending: Option<u8> = None;
    for (i, &w) in words.iter().enumerate() {
        let pc = PC + 4 * i as u32;
        let l = match pending {
            Some(r) => lift::lift_pending(pc, w, 0, r),
            None => lift::lift(pc, w, 0),
        }
        .expect("lifts");
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut st, &mut m, &mut NoIntrinsics).expect("runs");
        pending = l.pending_out;
    }
    if let Some(r) = pending {
        let v = st.regs[regs::LOAD_VAL.index()];
        st.regs[regs::gpr(r).index()] = v;
    }
    st
}

const NOP: u32 = 0;

#[test]
fn a_load_lands_one_instruction_late() {
    let lw = i_type(0x23, 1, 2, 0);
    let addu = r_type(2, 0, 3, 0, 0x21);
    let st = run_seq(
        &[lw, addu, addu],
        &[(1, 0x8001_0000), (2, 7)],
        &[(0x1_0000, 0x1234_5678)],
    );
    assert_eq!(gpr(&st, 3), 0x1234_5678, "the second reader sees the load");
    let st = run_seq(
        &[lw, addu, NOP],
        &[(1, 0x8001_0000), (2, 7)],
        &[(0x1_0000, 0x1234_5678)],
    );
    assert_eq!(gpr(&st, 3), 7, "the slot after a load reads the old value");
    assert_eq!(gpr(&st, 2), 0x1234_5678);
}

#[test]
fn a_write_in_the_load_slot_wins() {
    let lw = i_type(0x23, 1, 2, 0);
    let li = i_type(0x09, 0, 2, 5);
    let st = run_seq(
        &[lw, li, NOP],
        &[(1, 0x8001_0000)],
        &[(0x1_0000, 0x1234_5678)],
    );
    assert_eq!(gpr(&st, 2), 5);
}

#[test]
fn lwl_lwr_merge_with_the_load_in_flight() {
    let lwr = i_type(0x26, 1, 2, 0);
    let lwl = i_type(0x22, 1, 2, 3);
    let st = run_seq(
        &[lwr, lwl, NOP],
        &[(1, 0x8001_0000), (2, 0xAAAA_AAAA)],
        &[(0x1_0000, 0x4433_2211)],
    );
    assert_eq!(gpr(&st, 2), 0x4433_2211, "an aligned word through LWR+LWL");
    let lwr1 = i_type(0x26, 1, 2, 1);
    let lwl4 = i_type(0x22, 1, 2, 4);
    let st = run_seq(
        &[lwr1, lwl4, NOP],
        &[(1, 0x8001_0000), (2, 0xAAAA_AAAA)],
        &[(0x1_0000, 0x4433_2211), (0x1_0004, 0x8877_6655)],
    );
    assert_eq!(gpr(&st, 2), 0x5544_3322, "an unaligned word at +1");
}

fn gte_regs(init: &[(usize, u32)], cmd: u32) -> State {
    let mut st = State::new(regs::regs().len());
    for &(n, v) in init {
        let r = if n < 32 {
            regs::gte_data(n as u8)
        } else {
            regs::gte_ctrl((n - 32) as u8)
        };
        st.regs[r.index()] = u128::from(v);
    }
    st.regs[regs::STATUS.index()] = 0x4000_0000;
    let l = lift::lift(PC, cmd, 0).expect("lifts");
    l.block.verify().expect("verifies");
    let mut m = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    interp::run(&l.block, &mut st, &mut m, &mut NoIntrinsics).expect("runs");
    st
}

#[test]
fn the_gte_needs_its_status_bit() {
    let l = lift::lift(PC, 0x4A18_0001, 0).expect("lifts");
    let mut st = State::new(regs::regs().len());
    let mut m = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let out = interp::run(&l.block, &mut st, &mut m, &mut NoIntrinsics).expect("runs");
    assert!(matches!(out.flow, Flow::Trap(c) if c == EXC_GUARD + Exc::CpU.code()));
}

#[test]
fn gte_sqr_known_answer() {
    let cmd = 0x4A00_0000 | 0x28;
    let st = gte_regs(&[(9, 3), (10, 0xFFFF_FFFE), (11, 0x8000)], cmd);
    let r = |n: u8| st.regs[regs::gte_data(n).index()] as u32;
    assert_eq!(r(25), 9);
    assert_eq!(r(26), 4);
    assert_eq!(r(27), 0x4000_0000);
    assert_eq!(r(11), 0x7FFF, "IR3 saturates");
    assert_ne!(st.regs[regs::gte_ctrl(31).index()] as u32 & 0x0040_0000, 0);
}

/// Every hardware-verified case of ps1-tests gte/test-all (MIT), when
/// `RELIFT_PS1_TESTS` names the checkout: the command's inputs go in
/// through the register file, the command runs, and all 64 registers are
/// compared as the CPU reads them.
#[test]
fn gte_known_answers() {
    let Ok(root) = std::env::var("RELIFT_PS1_TESTS") else {
        eprintln!("gte_known_answers: RELIFT_PS1_TESTS not set, skipped");
        return;
    };
    let text = std::fs::read_to_string(format!("{root}/gte/test-all/tests.c")).expect("tests.c");
    let mut n = 0;
    let mut bad = Vec::new();
    for t in text.split("{ // test ").skip(1) {
        let nums = |from: &str, to: &str| -> Vec<u32> {
            let a = t.find(from).expect(from);
            let b = t[a..].find(to).map_or(t.len(), |x| a + x);
            t[a..b]
                .lines()
                .skip(1)
                .filter_map(|l| {
                    let l = l.trim().strip_prefix("0x")?;
                    u32::from_str_radix(&l[..8], 16).ok()
                })
                .collect()
        };
        let input = nums(".input", ".opcode");
        let output = nums(".output", "\n}");
        let op = t
            .lines()
            .find(|l| l.contains(".opcode"))
            .and_then(|l| l.split("0x").nth(1))
            .and_then(|l| u32::from_str_radix(&l[..8], 16).ok())
            .expect("opcode");
        assert_eq!((input.len(), output.len()), (64, 64));
        let mut st = State::new(regs::regs().len());
        st.regs[regs::STATUS.index()] = 0x4000_0000;
        let mut m = FlatMemory {
            base: 0,
            bytes: Vec::new(),
        };
        let mut step = |st: &mut State, w: u32| {
            let l = lift::lift(PC, w, 0).expect("lifts");
            interp::run(&l.block, st, &mut m, &mut NoIntrinsics).expect("runs");
        };
        let mtc2 = |i: u32| 0x4881_0000 | (i << 11);
        let ctc2 = |i: u32| 0x48C1_0000 | (i << 11);
        let mfc2 = |i: u32| 0x4801_0000 | (i << 11);
        let cfc2 = |i: u32| 0x4841_0000 | (i << 11);
        st.regs[regs::gpr(1).index()] = 0;
        for i in 0..32u32 {
            step(&mut st, mtc2(i));
        }
        for (i, v) in input.iter().enumerate() {
            st.regs[regs::gpr(1).index()] = u128::from(*v);
            let w = if i < 32 {
                mtc2(i as u32)
            } else {
                ctc2(i as u32 - 32)
            };
            step(&mut st, w);
        }
        if op != 0xFFFF_FFFF {
            step(&mut st, 0x4A00_0000 | (op & 0x01FF_FFFF));
        }
        let mut got = Vec::new();
        for i in 0..64u32 {
            let w = if i < 32 { mfc2(i) } else { cfc2(i - 32) };
            step(&mut st, w);
            got.push(st.regs[regs::LOAD_VAL.index()] as u32);
        }
        n += 1;
        if got != output {
            let d: Vec<String> = (0..64)
                .filter(|&i| got[i] != output[i])
                .map(|i| format!("r{i}: {:#x} want {:#x}", got[i], output[i]))
                .collect();
            bad.push(format!("test {n} funct {:#x}: {}", op & 0x3F, d.join("; ")));
        }
    }
    let key = |x: &str| {
        x.split("funct ")
            .nth(1)
            .and_then(|r| r.split(':').next())
            .unwrap_or("")
            .to_string()
    };
    let mut by: std::collections::BTreeMap<String, usize> = Default::default();
    let mut seen: std::collections::BTreeSet<String> = Default::default();
    for x in &bad {
        *by.entry(key(x)).or_default() += 1;
        if seen.insert(key(x)) {
            eprintln!("{x}");
        }
    }
    assert!(
        bad.is_empty(),
        "{} of {n} failed by funct: {by:?}",
        bad.len()
    );
    eprintln!("gte_known_answers: {n} cases, {} failed", bad.len());
    assert!(n > 1000, "{n} cases");
}
